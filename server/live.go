package main

import (
	"encoding/json"
	"net/http"
	"sync"
	"sync/atomic"
	"time"
)

// The live stream: GET /api/live, as server-sent events. A page that is open
// hears of every stored batch at once and does not have to ask again.
//
//	event: device   one device's row, as GET /api/devices gives it. Sent for every stored batch.
//	event: call     one call in full, as in GET /api/devices/{name}. Only with ?tail=NAME,
//	                and only for that device's tail batches.
//	event: batch    a batch of that device was stored: {tail, calls, calls_left_out}. Only
//	                with ?tail=NAME. It comes after the batch's call events.

// listenerQueue is how many entries wait for one browser. An entry is one
// device event, or everything a tailed batch brings: its call events and its
// batch event together. A browser that reads slower than that loses entries.
// It never holds up a device.
const listenerQueue = 256

type listener struct {
	ch      chan []byte  // events, ready to write
	tail    string       // the device whose calls it wants, or ""
	dropped atomic.Int64 // events it lost because its queue was full
}

// Hub hands each event to every open stream.
type Hub struct {
	mu        sync.Mutex
	listeners map[*listener]struct{}
	closed    chan struct{}
	closeOnce sync.Once
}

func newHub() *Hub {
	return &Hub{listeners: map[*listener]struct{}{}, closed: make(chan struct{})}
}

func (h *Hub) subscribe(tail string) *listener {
	l := &listener{ch: make(chan []byte, listenerQueue), tail: tail}
	h.mu.Lock()
	h.listeners[l] = struct{}{}
	h.mu.Unlock()
	return l
}

func (h *Hub) unsubscribe(l *listener) {
	h.mu.Lock()
	delete(h.listeners, l)
	h.mu.Unlock()
}

func (h *Hub) count() int {
	h.mu.Lock()
	defer h.mu.Unlock()
	return len(h.listeners)
}

// close ends every open stream. The server calls it when it stops: a stop
// must not wait for a browser.
func (h *Hub) close() {
	h.closeOnce.Do(func() { close(h.closed) })
}

// frame writes one event the way the stream carries it. Nothing when the data cannot be written as JSON.
func frame(event string, data any) []byte {
	body, err := json.Marshal(data)
	if err != nil {
		return nil
	}
	return append(append(append([]byte("event: "+event+"\ndata: "), body...), '\n'), '\n')
}

// publish queues one event for every listener, or with tailOf set only for
// those that tail that device. It never waits: a full queue loses the event.
func (h *Hub) publish(event string, data any, tailOf string) {
	h.send(frame(event, data), tailOf)
}

// send queues events that are already written out, as one entry: they reach a
// browser together or not at all. A tail batch may hold 2,000 calls. As one
// entry each they overran the queue, and the batch event behind them was lost.
func (h *Hub) send(msg []byte, tailOf string) {
	if len(msg) == 0 {
		return
	}
	h.mu.Lock()
	defer h.mu.Unlock()
	for l := range h.listeners {
		if tailOf != "" && l.tail != tailOf {
			continue
		}
		select {
		case l.ch <- msg:
		default:
			l.dropped.Add(1)
		}
	}
}

// GET /api/live[?tail=NAME]
func (a *App) handleLive(w http.ResponseWriter, r *http.Request) {
	flusher, ok := w.(http.Flusher)
	if !ok {
		apiError(w, http.StatusInternalServerError, "this connection cannot stream")
		return
	}
	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("Cache-Control", "no-store")
	w.Header().Set("X-Accel-Buffering", "no") // a proxy in front must not hold events back
	w.WriteHeader(http.StatusOK)
	w.Write([]byte(": connected\n\n"))
	flusher.Flush()

	l := a.hub.subscribe(r.URL.Query().Get("tail"))
	defer a.hub.unsubscribe(l)
	alive := time.NewTicker(15 * time.Second) // a comment line now and then keeps the connection open
	defer alive.Stop()
	for {
		select {
		case msg := <-l.ch:
			if _, err := w.Write(msg); err != nil {
				return
			}
		case <-alive.C:
			if _, err := w.Write([]byte(": alive\n\n")); err != nil {
				return
			}
		case <-r.Context().Done(): // the browser went away
			return
		case <-a.hub.closed:
			return
		}
		flusher.Flush()
	}
}
