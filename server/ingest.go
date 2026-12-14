package main

import (
	"encoding/json"
	"errors"
	"io/fs"
	"log"
	"net/http"
	"time"

	"msgscope/server/wire"
)

// App is the fleet server: its data, its clock and its settings.
type App struct {
	store *Store
	now   func() time.Time
	cfg   Config
	hub   *Hub   // the open live streams
	tails *tails // the live tails that were asked for
	web   fs.FS  // the built page, or nil when the server was built without it
}

func apiError(w http.ResponseWriter, status int, text string) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	json.NewEncoder(w).Encode(map[string]string{"error": text})
}

func (a *App) routes() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("/ingest", a.handleIngest)
	mux.HandleFunc("/api/devices", getOnly(a.handleDevices))
	mux.HandleFunc("/api/devices/{name}", getOnly(a.handleDevice))
	mux.HandleFunc("/api/devices/{name}/tail", a.handleTail)
	mux.HandleFunc("/api/fleet/pairs", getOnly(a.handleFleetPairs))
	mux.HandleFunc("/api/live", getOnly(a.handleLive))
	mux.HandleFunc("/api/", a.handleNoAPI)
	if a.cfg.NoMCP { // --no-mcp: the address answers like any other that is not there
		mux.HandleFunc("/mcp", a.handleNoMCP)
	} else {
		mux.HandleFunc("/mcp", a.handleMCP)
	}
	mux.HandleFunc("/", a.handleWeb)
	return mux
}

// What a device gets back for a batch (docs/wire-format.md).
type ingestAnswer struct {
	OK     bool   `json:"ok"`
	Repeat bool   `json:"repeat,omitempty"`
	TailS  *int   `json:"tail_s,omitempty"`
	Error  string `json:"error,omitempty"`
}

func answer(w http.ResponseWriter, status int, body ingestAnswer) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	json.NewEncoder(w).Encode(body)
}

// POST /ingest: one batch from one device.
//
//	200  stored, or a repeat that was already stored: the device takes it out of its queue
//	400  the batch is wrong and always will be: the device drops it
//	500  the server could not store it: the device sends it again later
func (a *App) handleIngest(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		w.Header().Set("Allow", http.MethodPost)
		answer(w, http.StatusMethodNotAllowed, ingestAnswer{Error: "send a batch with POST"})
		return
	}
	// One byte more than a batch may have, so that wire.Parse sees it is too big and says so.
	batch, err := wire.Parse(http.MaxBytesReader(w, r.Body, wire.MaxBatchBytes+1))
	if err != nil {
		if !errors.Is(err, wire.ErrBadBatch) {
			err = errors.New("the batch could not be read to its end")
		}
		answer(w, http.StatusBadRequest, ingestAnswer{Error: err.Error()})
		return
	}

	now := a.now().UnixMilli()
	repeat, err := a.store.Ingest(batch, now)
	if err != nil {
		log.Printf("ingest: device %q, batch %d: %v", batch.Hello.Device, batch.Hello.Seq, err)
		answer(w, http.StatusInternalServerError, ingestAnswer{Error: "the batch could not be stored"})
		return
	}
	if !repeat { // a repeat stored nothing new, so the open pages have nothing to hear
		a.tellListeners(&batch.Hello, batch.Calls, now)
	}
	// Every answer says how long the device should still tail, a repeat's too:
	// the answer that said it first may be the one that was lost.
	tail := a.tails.left(batch.Hello.Device, now)
	answer(w, http.StatusOK, ingestAnswer{OK: true, Repeat: repeat, TailS: &tail})
}
