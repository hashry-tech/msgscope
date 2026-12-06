package main

import (
	"bufio"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"
)

type liveEvent struct {
	name string
	data string
}

// A real server on a port of its own: a stream needs a real connection. When
// the test ends, the hub is closed first, so that no open stream holds up the stop.
func serve(t *testing.T, app *App) *httptest.Server {
	t.Helper()
	srv := httptest.NewServer(app.routes())
	t.Cleanup(func() {
		app.hub.close()
		srv.Close()
	})
	return srv
}

// Opens GET /api/live on a running test server and hands the events over a channel.
// The stream is closed when the test ends.
func listen(t *testing.T, srv *httptest.Server, query string) <-chan liveEvent {
	t.Helper()
	req, _ := http.NewRequest(http.MethodGet, srv.URL+"/api/live"+query, nil)
	resp, err := srv.Client().Do(req)
	if err != nil {
		t.Fatal(err)
	}
	if resp.StatusCode != 200 || !strings.HasPrefix(resp.Header.Get("Content-Type"), "text/event-stream") {
		t.Fatalf("GET /api/live: %d %q", resp.StatusCode, resp.Header.Get("Content-Type"))
	}
	t.Cleanup(func() { resp.Body.Close() })
	events := make(chan liveEvent, 1024)
	go func() {
		defer close(events)
		var ev liveEvent
		sc := bufio.NewScanner(resp.Body)
		sc.Buffer(make([]byte, 64*1024), 1024*1024)
		for sc.Scan() {
			line := sc.Text()
			switch {
			case strings.HasPrefix(line, "event: "):
				ev.name = line[7:]
			case strings.HasPrefix(line, "data: "):
				ev.data = line[6:]
			case line == "" && ev.name != "":
				events <- ev
				ev = liveEvent{}
			}
		}
	}()
	return events
}

// The next event of this name, or a failed test after two seconds.
func next(t *testing.T, events <-chan liveEvent, name string) liveEvent {
	t.Helper()
	deadline := time.After(2 * time.Second)
	for {
		select {
		case ev, ok := <-events:
			if !ok {
				t.Fatalf("the stream ended while waiting for a %q event", name)
			}
			if ev.name == name {
				return ev
			}
		case <-deadline:
			t.Fatalf("no %q event in two seconds", name)
		}
	}
}

// No event of this name for a little while.
func none(t *testing.T, events <-chan liveEvent, name string) {
	t.Helper()
	deadline := time.After(150 * time.Millisecond)
	for {
		select {
		case ev := <-events:
			if ev.name == name {
				t.Errorf("a %q event that should not have come: %s", name, ev.data)
				return
			}
		case <-deadline:
			return
		}
	}
}

func send(t *testing.T, srv *httptest.Server, body string) {
	t.Helper()
	resp, err := srv.Client().Post(srv.URL+"/ingest", "application/x-ndjson", strings.NewReader(body))
	if err != nil {
		t.Fatal(err)
	}
	resp.Body.Close()
	if resp.StatusCode != 200 {
		t.Fatalf("POST /ingest: %d", resp.StatusCode)
	}
}

// Waits until the hub has `want` listeners.
func listeners(t *testing.T, app *App, want int) {
	t.Helper()
	for end := time.Now().Add(2 * time.Second); time.Now().Before(end); time.Sleep(5 * time.Millisecond) {
		if app.hub.count() == want {
			return
		}
	}
	t.Fatalf("listeners: %d, want %d", app.hub.count(), want)
}

func TestLiveSendsADeviceEvent(t *testing.T) {
	app, _ := newApp(t)
	srv := serve(t, app)
	events := listen(t, srv, "")
	listeners(t, app, 1)

	send(t, srv, batchRows("car-2", "run-a", 1, sumLine("demo_client", "demo_server", "0x200", "ok", 120, 6_000_000, 51_000), openLine))
	var d DeviceRow
	if err := json.Unmarshal([]byte(next(t, events, "device").data), &d); err != nil {
		t.Fatal(err)
	}
	// the same row GET /api/devices gives for it
	if d.Name != "car-2" || d.State != "online" || d.CallsPerS != 2 || d.BlockedNow != 1 || d.WorstUs == nil || *d.WorstUs != 51_000 {
		t.Errorf("the device event: %+v", d)
	}

	send(t, srv, batchRows("car-2", "run-a", 1)) // a repeat stores nothing, and tells the page nothing
	none(t, events, "device")
	send(t, srv, batchRows("car-9", "run-a", 1)) // every device's batches come, whichever page is open
	if err := json.Unmarshal([]byte(next(t, events, "device").data), &d); err != nil || d.Name != "car-9" {
		t.Errorf("the second device event: %+v (%v)", d, err)
	}
}

const tailHello = `{"k":"hello","v":1,"device":"car-2","run":"run-a","seq":%s,"from_us":0,"to_us":1000000,"tail":%s}` + "\n"

func tailBatch(seq, tail string, calls int) string {
	body := strings.Replace(strings.Replace(tailHello, "%s", seq, 1), "%s", tail, 1)
	for i := 0; i < calls; i++ {
		body += callLine + "\n"
	}
	return body
}

func TestLiveTailSendsCalls(t *testing.T) {
	app, _ := newApp(t)
	srv := serve(t, app)
	tailing := listen(t, srv, "?tail=car-2")
	also := listen(t, srv, "?tail=car-2") // edge case: two people tail the same device
	fleet := listen(t, srv, "")           // the fleet page: no tail
	other := listen(t, srv, "?tail=car-7")
	listeners(t, app, 4)

	send(t, srv, tailBatch("1", "true", 3))
	for _, events := range []<-chan liveEvent{tailing, also} {
		for i := 0; i < 3; i++ {
			var c struct {
				Client, Server, Type, Result string
				TotalUs                      int64 `json:"total_us"`
				TMs                          int64 `json:"t_ms"`
			}
			if err := json.Unmarshal([]byte(next(t, events, "call").data), &c); err != nil {
				t.Fatal(err)
			}
			// the same shape as a call in GET /api/devices/{name}
			if c.Client != "demo_client" || c.Server != "demo_server" || c.Type != "0x200" || c.Result != "ETIMEDOUT" || c.TotalUs != 100_900 || c.TMs == 0 {
				t.Errorf("call event %d: %+v", i, c)
			}
		}
	}
	next(t, fleet, "device") // everyone hears that the device sent
	next(t, other, "device")
	none(t, fleet, "call") // but only who asked for this device's tail gets its calls
	none(t, other, "call")

	send(t, srv, tailBatch("2", "false", 2)) // a normal batch: its slow calls are stored, not streamed
	none(t, tailing, "call")
}

// Edge case: a browser that reads slowly, or a closed laptop lid. It loses events. Ingest is not held up.
func TestLiveSlowListenerDoesNotBlockIngest(t *testing.T) {
	app, _ := newApp(t)
	stuck := app.hub.subscribe("") // a listener that never reads
	defer app.hub.unsubscribe(stuck)

	start := time.Now()
	for i := 1; i <= 600; i++ {
		if code, _ := post(t, app, batchRows("car-1", "run-a", i)); code != 200 {
			t.Fatalf("batch %d: %d", i, code)
		}
	}
	if took := time.Since(start); took > 20*time.Second {
		t.Errorf("600 batches took %v with a listener that does not read", took)
	}
	if n := count(t, app, `SELECT last_seq FROM runs`); n != 600 {
		t.Errorf("stored up to batch %d, want 600", n)
	}
	if got, lost := len(stuck.ch), stuck.dropped.Load(); got != cap(stuck.ch) || lost != int64(600-cap(stuck.ch)) {
		t.Errorf("the stuck listener holds %d events and lost %d: want its queue full (%d) and the rest counted", got, lost, cap(stuck.ch))
	}
}

func TestLiveListenerGone(t *testing.T) {
	app, _ := newApp(t)
	srv := serve(t, app)

	req, _ := http.NewRequest(http.MethodGet, srv.URL+"/api/live", nil)
	resp, err := srv.Client().Do(req)
	if err != nil {
		t.Fatal(err)
	}
	listeners(t, app, 1)
	resp.Body.Close() // the browser tab is closed
	listeners(t, app, 0)
	send(t, srv, batchRows("car-1", "run-a", 1)) // and a batch after that is fine

	// When the server stops, open streams end by themselves: a stop must not wait for a browser.
	events := listen(t, srv, "")
	listeners(t, app, 1)
	app.hub.close()
	select {
	case _, open := <-events:
		if open {
			t.Error("an event came after the hub was closed")
		}
	case <-time.After(2 * time.Second):
		t.Error("the stream was still open two seconds after the hub closed")
	}
}

// Review finding: a tail batch of a busy device holds up to 2,000 calls, and a
// stream queues 256 events. The calls went out one event each, so most of a
// big batch was lost on the way, and often the `batch` event after them too.
func TestLiveTailSendsEveryCallOfABigBatch(t *testing.T) {
	app, _ := newApp(t)
	srv := serve(t, app)
	events := listen(t, srv, "?tail=car-2")
	listeners(t, app, 1)

	const calls = 1500
	send(t, srv, tailBatch("1", "true", calls))
	got := 0
	deadline := time.After(5 * time.Second)
	for {
		select {
		case ev, ok := <-events:
			if !ok {
				t.Fatalf("the stream ended after %d call events", got)
			}
			switch ev.name {
			case "call":
				got++
			case "batch":
				var b BatchEvent
				if err := json.Unmarshal([]byte(ev.data), &b); err != nil || b.Calls != calls || !b.Tail {
					t.Errorf("the batch event: %s (%v)", ev.data, err)
				}
				if got != calls {
					t.Errorf("call events before the batch event: %d, want %d", got, calls)
				}
				return
			}
		case <-deadline:
			t.Fatalf("no batch event in five seconds; %d of %d call events came", got, calls)
		}
	}
}
