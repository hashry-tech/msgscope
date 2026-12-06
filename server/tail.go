package main

import (
	"encoding/json"
	"io"
	"net/http"
	"sync"
)

// A live tail: for a minute one device sends every call, once a second.
//
// The server cannot call a device. So a tail that is asked for waits here,
// and the device hears of it in the answer to its next batch: tail_s, the
// seconds that are left. Every answer carries it, not only the first one,
// because an answer can get lost. The device counts
// the time down by itself.
//
// Kept in memory only: a server that is started again has forgotten its tails.

const (
	defaultTailS = 60
	maxTailS     = 300 // no tail runs longer than five minutes
)

type tails struct {
	mu    sync.Mutex
	until map[string]int64 // device name -> when its tail ends, on the server's clock in ms
}

func newTails() *tails { return &tails{until: map[string]int64{}} }

// ask sets the end of the device's tail. A second request moves it.
func (t *tails) ask(device string, untilMs int64) {
	t.mu.Lock()
	t.until[device] = untilMs
	t.mu.Unlock()
}

// left gives the seconds left of the device's tail, rounded up, or 0.
func (t *tails) left(device string, nowMs int64) int {
	t.mu.Lock()
	defer t.mu.Unlock()
	until, ok := t.until[device]
	if !ok {
		return 0
	}
	if until <= nowMs {
		delete(t.until, device) // over: forget it
		return 0
	}
	return int((until - nowMs + 999) / 1000)
}

// POST /api/devices/{name}/tail   body: {"seconds": N}, or nothing for 60
func (a *App) handleTail(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		w.Header().Set("Allow", "POST")
		apiError(w, http.StatusMethodNotAllowed, "ask for a tail with POST")
		return
	}
	seconds := defaultTailS
	body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 1024))
	if err != nil {
		apiError(w, http.StatusBadRequest, "the request is too long")
		return
	}
	if len(body) > 0 {
		var ask struct {
			Seconds *int `json:"seconds"`
		}
		if err := json.Unmarshal(body, &ask); err != nil || ask.Seconds == nil || *ask.Seconds < 1 {
			apiError(w, http.StatusBadRequest, `the body must be like {"seconds": 60}, with a whole number of 1 or more`)
			return
		}
		seconds = min(*ask.Seconds, maxTailS)
	}

	now := a.now().UnixMilli()
	name := r.PathValue("name")
	found, err := a.store.HasDevice(name)
	if err != nil {
		a.apiFailed(w, r, err)
		return
	}
	if !found {
		apiError(w, http.StatusNotFound, "no device has this name")
		return
	}
	until := now + int64(seconds)*1000
	a.tails.ask(name, until)
	apiJSON(w, struct {
		NowMs   int64  `json:"now_ms"`
		Device  string `json:"device"`
		Seconds int    `json:"seconds"`
		UntilMs int64  `json:"until_ms"`
	}{now, name, seconds, until})
}
