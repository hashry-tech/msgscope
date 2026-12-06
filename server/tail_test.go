package main

import (
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"
)

// POST /api/devices/{name}/tail with this body. Gives the status and the answer.
func askTail(t *testing.T, app *App, name, body string) (int, map[string]any) {
	t.Helper()
	rec := httptest.NewRecorder()
	app.routes().ServeHTTP(rec, httptest.NewRequest(http.MethodPost, "/api/devices/"+name+"/tail", strings.NewReader(body)))
	var answer map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &answer); err != nil {
		t.Fatalf("the answer is not JSON: %d %q", rec.Code, rec.Body.String())
	}
	return rec.Code, answer
}

// The tail_s a device gets back for its next batch.
func tailS(t *testing.T, app *App, device string, seq int) float64 {
	t.Helper()
	code, answer := post(t, app, batchRows(device, "run-a", seq))
	if code != 200 {
		t.Fatalf("batch %d of %s: %d %v", seq, device, code, answer)
	}
	return answer["tail_s"].(float64)
}

func TestTailIsInEveryAnswer(t *testing.T) {
	app, clock := newApp(t)
	if s := tailS(t, app, "car-1", 1); s != 0 {
		t.Errorf("nobody asked: tail_s is %v, want 0", s)
	}
	tailS(t, app, "car-2", 1)

	code, answer := askTail(t, app, "car-1", `{"seconds":60}`)
	if code != 200 || answer["seconds"] != float64(60) || answer["until_ms"] != float64(noon.UnixMilli()+60_000) {
		t.Fatalf("asking for a tail: %d %v", code, answer)
	}
	if s := tailS(t, app, "car-1", 2); s != 60 {
		t.Errorf("the next answer: tail_s is %v, want 60", s)
	}
	clock.t = noon.Add(10 * time.Second)
	if s := tailS(t, app, "car-1", 3); s != 50 { // not only the first answer: every one, with the time that is left
		t.Errorf("10 s later: tail_s is %v, want 50", s)
	}
	clock.t = noon.Add(20500 * time.Millisecond)
	if s := tailS(t, app, "car-1", 4); s != 40 { // 39.5 s left: rounded up, so the device does not stop before the page does
		t.Errorf("20.5 s later: tail_s is %v, want 40", s)
	}
	if s := tailS(t, app, "car-2", 2); s != 0 { // another device hears nothing of it
		t.Errorf("another device: tail_s is %v, want 0", s)
	}
	var d struct {
		TailS int `json:"tail_s"`
	}
	if get(t, app, "/api/devices/car-1", &d); d.TailS != 40 { // a page that is opened during a tail shows it
		t.Errorf("GET /api/devices/car-1: tail_s is %d, want 40", d.TailS)
	}
	if get(t, app, "/api/devices/car-2", &d); d.TailS != 0 {
		t.Errorf("GET /api/devices/car-2: tail_s is %d, want 0", d.TailS)
	}

	// Edge case: two people tail the same device. The later click moves the end.
	if code, answer := askTail(t, app, "car-1", ""); code != 200 || answer["seconds"] != float64(60) { // no body: 60 seconds
		t.Fatalf("asking again with no body: %d %v", code, answer)
	}
	if s := tailS(t, app, "car-1", 5); s != 60 {
		t.Errorf("after the second click: tail_s is %v, want 60", s)
	}
}

// Step for step: a lost answer must not leave the page waiting for a tail
// that never starts. Rule TailAgrees.
func TestF3LostAnswerDoesNotStrandTheTail(t *testing.T) {
	app, clock := newApp(t)
	post(t, app, batchRows("car-2", "run-a", 4))
	askTail(t, app, "car-2", `{"seconds":60}`) // 1. someone clicks "Live tail"
	clock.t = noon.Add(3 * time.Second)
	_, first := post(t, app, batchRows("car-2", "run-a", 5)) // 2. the device's next batch: its answer says "tail"
	if first["tail_s"] != float64(57) {
		t.Fatalf("the first answer: %v, want tail_s 57", first)
	}
	clock.t = noon.Add(5 * time.Second)                      // 3. that answer is lost
	_, again := post(t, app, batchRows("car-2", "run-a", 5)) // 4. the device sends the batch again
	if again["repeat"] != true || again["tail_s"] != float64(55) {
		t.Errorf("the answer to the repeat: %v, want repeat and tail_s 55: the server must say it again", again)
	}
	clock.t = noon.Add(6 * time.Second) // 5. the device tails. Each tail batch hears how long is left.
	if _, answer := post(t, app, tailBatch("6", "true", 2)); answer["tail_s"] != float64(54) {
		t.Errorf("the answer to a tail batch: %v, want tail_s 54", answer)
	}
}

func TestTailEnds(t *testing.T) {
	app, clock := newApp(t)
	tailS(t, app, "car-1", 1)
	askTail(t, app, "car-1", `{"seconds":60}`)
	for _, step := range []struct {
		after time.Duration
		want  float64
	}{{59 * time.Second, 1}, {59900 * time.Millisecond, 1}, {60 * time.Second, 0}, {61 * time.Second, 0}, {time.Hour, 0}} {
		clock.t = noon.Add(step.after)
		if s := tailS(t, app, "car-1", 2+int(step.after/time.Millisecond)); s != step.want {
			t.Errorf("%v after the click: tail_s is %v, want %v", step.after, s, step.want)
		}
	}

	// Edge case: a tail is asked for a device that is offline. The server takes it: the
	// device may come back in time. If it does not, the time just runs out.
	clock.t = noon.Add(3 * time.Hour)
	if code, answer := askTail(t, app, "car-1", `{"seconds":30}`); code != 200 || answer["seconds"] != float64(30) {
		t.Errorf("a tail for an offline device: %d %v, want 200", code, answer)
	}
	clock.t = noon.Add(3*time.Hour + 31*time.Second)
	var d struct {
		TailS int `json:"tail_s"`
	}
	if get(t, app, "/api/devices/car-1", &d); d.TailS != 0 {
		t.Errorf("31 s later, the device never sent: tail_s is %d, want 0", d.TailS)
	}
}

func TestTailLimit(t *testing.T) {
	app, _ := newApp(t)
	tailS(t, app, "car-1", 1)
	if code, answer := askTail(t, app, "car-1", `{"seconds":1000}`); code != 200 || answer["seconds"] != float64(300) {
		t.Errorf("1000 seconds: %d %v, want 200 with 300: no tail runs longer than five minutes", code, answer)
	}
	if s := tailS(t, app, "car-1", 2); s != 300 {
		t.Errorf("tail_s after asking for 1000: %v, want 300", s)
	}
	for _, bad := range []string{`{"seconds":0}`, `{"seconds":-5}`, `{"seconds":"abc"}`, `{"seconds":1.5}`, `{"seconds":`, `[60]`, `60 seconds`} {
		if code, answer := askTail(t, app, "car-1", bad); code != 400 || answer["error"] == nil {
			t.Errorf("body %s: %d %v, want 400 with an error", bad, code, answer)
		}
	}
	if s := tailS(t, app, "car-1", 3); s != 300 { // a refused request changes nothing
		t.Errorf("tail_s after refused requests: %v, want 300", s)
	}
	rec := httptest.NewRecorder()
	app.routes().ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/api/devices/car-1/tail", nil))
	if rec.Code != http.StatusMethodNotAllowed {
		t.Errorf("GET on the tail address: %d, want 405", rec.Code)
	}
}

func TestTailUnknownDevice(t *testing.T) {
	app, _ := newApp(t)
	if code, answer := askTail(t, app, "nobody", `{"seconds":60}`); code != 404 || answer["error"] == nil {
		t.Errorf("a tail for a device that never sent: %d %v, want 404 with an error", code, answer)
	}
	// and a device of that name that shows up later is not told to tail
	if s := tailS(t, app, "nobody", 1); s != 0 {
		t.Errorf("tail_s for a device that was not known when asked: %v, want 0", s)
	}
}

func callWith(totalUs int, result, show string) string {
	return fmt.Sprintf(`{"k":"call","t":"x","end_us":900000,"client":{"pid":1,"tid":1,"name":"demo_client"},"server":{"pid":2,"tid":1,"name":"demo_server"},`+
		`"wait_us":1,"service_us":%d,"total_us":%d,"result":%q,"show_type":"0x200","show_result":%q}`, totalUs, totalUs, result, show)
}

func tailBatchWith(device string, seq int, hello string, calls ...string) string {
	body := fmt.Sprintf(`{"k":"hello","v":1,"device":%q,"run":"run-a","seq":%d,"from_us":0,"to_us":1000000%s}`+"\n", device, seq, hello)
	for _, c := range calls {
		body += c + "\n"
	}
	return body
}

// During a tail every call is sent. The live stream gets them all. The history keeps
// only what it always keeps: the slow ones, and those with no reply.
func TestTailBatchStoresOnlyNotableCalls(t *testing.T) {
	app, _ := newApp(t)
	srv := serve(t, app)
	tailing := listen(t, srv, "?tail=car-2")
	fleet := listen(t, srv, "")
	listeners(t, app, 2)

	calls := []string{
		callWith(25, "reply", "ok"),             // fast: only for the live stream
		callWith(51_000, "reply", "ok"),         // slow: the device's limit is 10 ms
		callWith(400, "unblocked", "ETIMEDOUT"), // no reply, however short
		callWith(9_999, "reply", "ENOENT"),      // an error, but answered and under the limit
		callWith(10_000, "reply", "ok"),         // at the limit: slow
	}
	send(t, srv, tailBatchWith("car-2", 1, `,"slow_us":10000,"calls_left_out":7,"tail":true`, calls...))
	if n := count(t, app, `SELECT count(*) FROM calls`); n != 3 {
		t.Errorf("stored calls of a tail batch: %d, want 3 (the slow one, the one at the limit, the one with no reply)", n)
	}
	if n := count(t, app, `SELECT count(*) FROM calls WHERE total_us IN (51000, 400, 10000)`); n != 3 {
		t.Errorf("the wrong calls were stored: %d of the three wanted", n)
	}
	for i := 0; i < 5; i++ { // the page still gets every one
		next(t, tailing, "call")
	}
	var b struct {
		Tail         bool  `json:"tail"`
		Calls        int   `json:"calls"`
		CallsLeftOut int64 `json:"calls_left_out"`
	}
	send(t, srv, tailBatchWith("car-2", 2, `,"slow_us":10000,"tail":true`)) // a second in which nothing was called
	for i, want := range []struct {
		calls   int
		leftOut int64
	}{{5, 7}, {0, 0}} {
		if err := json.Unmarshal([]byte(next(t, tailing, "batch").data), &b); err != nil || !b.Tail || b.Calls != want.calls || b.CallsLeftOut != want.leftOut {
			t.Errorf("batch event %d: %+v (%v), want a tail batch with %d calls and %d left out", i+1, b, err, want.calls, want.leftOut)
		}
	}
	send(t, srv, tailBatchWith("car-2", 3, `,"slow_us":10000,"tail":false`, calls[1])) // the tail is over on the device
	if err := json.Unmarshal([]byte(next(t, tailing, "batch").data), &b); err != nil || b.Tail || b.Calls != 1 {
		t.Errorf("the batch event of a normal batch: %+v (%v), want tail false", b, err)
	}
	next(t, fleet, "device")
	none(t, fleet, "batch") // only who tails the device hears of its batches

	// a normal batch: the device chose its calls, all are stored
	send(t, srv, tailBatchWith("car-3", 1, `,"slow_us":10000,"tail":false`, calls[0], calls[1]))
	if n := count(t, app, `SELECT count(*) FROM calls c JOIN devices d ON d.id = c.device_id WHERE d.name = 'car-3'`); n != 2 {
		t.Errorf("stored calls of a normal batch: %d, want 2", n)
	}
	// an older msgscope sends no slow_us: every call of its tail batch is kept, as before
	send(t, srv, tailBatchWith("car-4", 1, `,"tail":true`, calls...))
	if n := count(t, app, `SELECT count(*) FROM calls c JOIN devices d ON d.id = c.device_id WHERE d.name = 'car-4'`); n != 5 {
		t.Errorf("stored calls of a tail batch with no slow_us: %d, want 5", n)
	}
}
