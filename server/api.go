package main

import (
	"encoding/json"
	"log"
	"net/http"
	"strconv"

	"msgscope/server/wire"
)

// What the page reads. Every answer is JSON. An error is {"error": "..."}.
//
//	GET /api/devices               every device, the worst first
//	GET /api/devices/{name}        one device: its rows, its blocked calls, its newest calls in full
//	GET /api/fleet/pairs           the rows of all devices added up
//
// The two with rows take ?minutes=N: how far to look back. Without it: 15.

const (
	defaultMinutes = 15
	maxMinutes     = 24 * 60
	callsShown     = 200 // the newest calls in full that a device page gets
)

func apiJSON(w http.ResponseWriter, body any) {
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	json.NewEncoder(w).Encode(body)
}

// getOnly answers 405 to anything but a GET.
func getOnly(h http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodGet && r.Method != http.MethodHead {
			w.Header().Set("Allow", "GET")
			apiError(w, http.StatusMethodNotAllowed, "this address only takes GET")
			return
		}
		h(w, r)
	}
}

func (a *App) apiFailed(w http.ResponseWriter, r *http.Request, err error) {
	log.Printf("%s %s: %v", r.Method, r.URL.Path, err)
	apiError(w, http.StatusInternalServerError, "the data could not be read")
}

// minutes reads ?minutes=N. It answers 400 itself, and gives false, when N is not 1 to 1440.
func minutes(w http.ResponseWriter, r *http.Request) (int, bool) {
	text := r.URL.Query().Get("minutes")
	if text == "" {
		return defaultMinutes, true
	}
	n, err := strconv.Atoi(text)
	if err != nil || n < 1 || n > maxMinutes {
		apiError(w, http.StatusBadRequest, "minutes must be a whole number from 1 to "+strconv.Itoa(maxMinutes))
		return 0, false
	}
	return n, true
}

func (a *App) handleDevices(w http.ResponseWriter, r *http.Request) {
	now := a.now().UnixMilli()
	devices, err := a.store.Devices(now, a.cfg, "")
	if err != nil {
		a.apiFailed(w, r, err)
		return
	}
	apiJSON(w, struct {
		NowMs   int64       `json:"now_ms"`
		Devices []DeviceRow `json:"devices"`
	}{now, devices})
}

func (a *App) handleDevice(w http.ResponseWriter, r *http.Request) {
	mins, ok := minutes(w, r)
	if !ok {
		return
	}
	now := a.now().UnixMilli()
	var found []DeviceRow
	var err error
	if name := r.PathValue("name"); name != "" {
		if found, err = a.store.Devices(now, a.cfg, name); err != nil {
			a.apiFailed(w, r, err)
			return
		}
	}
	if len(found) == 0 {
		apiError(w, http.StatusNotFound, "no device has this name")
		return
	}
	d := found[0]

	pairs, err := a.store.Pairs(d.id, now-int64(mins)*60*1000)
	if err != nil {
		a.apiFailed(w, r, err)
		return
	}
	open := []OpenRow{} // an offline device's blocked calls are old news, as in its row
	if d.State != "offline" {
		if open, err = a.store.OpenNow(d.id); err != nil {
			a.apiFailed(w, r, err)
			return
		}
	}
	calls, err := a.store.Calls(d.id, callsShown)
	if err != nil {
		a.apiFailed(w, r, err)
		return
	}
	apiJSON(w, struct {
		NowMs   int64     `json:"now_ms"`
		Device  DeviceRow `json:"device"`
		TailS   int       `json:"tail_s"` // seconds left of a live tail that was asked for; 0: none
		Minutes int       `json:"minutes"`
		Pairs   []PairRow `json:"pairs"`
		Open    []OpenRow `json:"open"`
		Calls   []CallRow `json:"calls"`
	}{now, d, a.tails.left(d.Name, now), mins, pairs, open, calls})
}

func (a *App) handleFleetPairs(w http.ResponseWriter, r *http.Request) {
	mins, ok := minutes(w, r)
	if !ok {
		return
	}
	now := a.now().UnixMilli()
	pairs, err := a.store.FleetPairs(now - int64(mins)*60*1000)
	if err != nil {
		a.apiFailed(w, r, err)
		return
	}
	apiJSON(w, struct {
		NowMs   int64       `json:"now_ms"`
		Minutes int         `json:"minutes"`
		Pairs   []FleetPair `json:"pairs"`
	}{now, mins, pairs})
}

// Any other address under /api/.
func (a *App) handleNoAPI(w http.ResponseWriter, r *http.Request) {
	apiError(w, http.StatusNotFound, "there is nothing at this address")
}

// BatchEvent tells who tails a device that one of its batches was stored.
type BatchEvent struct {
	Tail         bool  `json:"tail"`           // it was made during a tail: its calls came just before this event
	Calls        int   `json:"calls"`          // how many call lines it held
	CallsLeftOut int64 `json:"calls_left_out"` // calls that did not fit into it
}

// tellListeners tells the open pages about a batch that was just stored: the
// device's new row to all. To who tails that device: the calls of a tail
// batch, and then a `batch` event. A tail batch may hold no call, and the
// page still has to know that the tail has started.
// A failure here is only logged: the batch is stored, and the device must hear that.
func (a *App) tellListeners(h *wire.Hello, calls []wire.Call, nowMs int64) {
	if a.hub.count() == 0 {
		return
	}
	row, err := a.store.Devices(nowMs, a.cfg, h.Device)
	if err != nil || len(row) == 0 {
		log.Printf("live: device %q: its row could not be read: %v", h.Device, err)
	} else {
		a.hub.publish("device", row[0], "")
	}
	// The calls and the batch event go out as one entry of each listener's queue.
	var forTail []byte
	if h.Tail {
		for i := range calls {
			forTail = append(forTail, frame("call", callRow(h, &calls[i], nowMs))...)
		}
	}
	forTail = append(forTail, frame("batch", BatchEvent{Tail: h.Tail, Calls: len(calls), CallsLeftOut: h.CallsLeftOut})...)
	a.hub.send(forTail, h.Device)
}
