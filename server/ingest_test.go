package main

import (
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"testing/fstest"
	"time"
)

// A clock the test moves by hand.
type fakeClock struct{ t time.Time }

func (c *fakeClock) now() time.Time { return c.t }

var noon = time.Date(2026, 12, 4, 12, 0, 0, 0, time.UTC)

// A server with an empty data file in a folder of the test's own.
func newApp(t *testing.T) (*App, *fakeClock) {
	t.Helper()
	return openApp(t, filepath.Join(t.TempDir(), "test.db"))
}

func openApp(t *testing.T, path string) (*App, *fakeClock) {
	t.Helper()
	store, err := OpenStore(path)
	if err != nil {
		t.Fatalf("OpenStore: %v", err)
	}
	t.Cleanup(func() { store.Close() })
	clock := &fakeClock{t: noon}
	cfg, err := parseFlags(nil) // the settings a server has when it is started with no flag
	if err != nil {
		t.Fatal(err)
	}
	return &App{store: store, now: clock.now, cfg: cfg, hub: newHub(), tails: newTails(), web: testPage}, clock
}

// A stand-in for the built page: what `npm run build` leaves in web/build.
var testPage = fstest.MapFS{
	"index.html":              {Data: []byte("<!doctype html><title>msgscope fleet</title><script src=/_app/immutable/start.js></script>")},
	"_app/immutable/start.js": {Data: []byte("console.log('the page')")},
	"_app/version.json":       {Data: []byte(`{"version":"1"}`)},
	"robots.txt":              {Data: []byte("User-agent: *\nDisallow: /\n")},
}

// Sends one batch to POST /ingest and gives the status and the answer.
func post(t *testing.T, app *App, body string) (int, map[string]any) {
	t.Helper()
	rec := httptest.NewRecorder()
	app.routes().ServeHTTP(rec, httptest.NewRequest(http.MethodPost, "/ingest", strings.NewReader(body)))
	var answer map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &answer); err != nil {
		t.Fatalf("the answer is not JSON: %q", rec.Body.String())
	}
	return rec.Code, answer
}

// The one number a query gives.
func count(t *testing.T, app *App, query string, args ...any) int64 {
	t.Helper()
	var n int64
	if err := app.store.db.QueryRow(query, args...).Scan(&n); err != nil {
		t.Fatalf("%s: %v", query, err)
	}
	return n
}

func testdata(t *testing.T, name string) string {
	t.Helper()
	b, err := os.ReadFile(filepath.Join("wire", "testdata", name))
	if err != nil {
		t.Fatal(err)
	}
	return string(b)
}

// A small batch: one summary row with n calls.
func batch(device, run string, seq, n int) string {
	return fmt.Sprintf(`{"k":"hello","v":1,"device":%q,"run":%q,"seq":%d,"from_us":0,"to_us":10000000,"release":"8.0.0","machine":"x86pc"}`+"\n"+
		`{"k":"sum","client":"demo_client","server":"demo_server","type":"0x200","result":"ok","n":%d,"total_us":%d,"max_us":51000}`+"\n",
		device, run, seq, n, n*51000)
}

func TestIngestStoresABatch(t *testing.T) {
	app, _ := newApp(t)
	code, answer := post(t, app, testdata(t, "hand-made.ndjson"))
	if code != 200 || answer["ok"] != true || answer["tail_s"] != float64(0) || answer["repeat"] != nil {
		t.Fatalf("got %d %v, want 200 with ok and tail_s 0", code, answer)
	}

	if n := count(t, app, `SELECT count(*) FROM devices WHERE name = 'car-2' AND release = '8.0.0' AND machine = 'x86pc' AND lost = 0 AND partial = 1 AND dropped_batches = 0`); n != 1 {
		t.Errorf("the device row: got %d, want 1", n)
	}
	if n := count(t, app, `SELECT last_seq FROM runs WHERE run = '6751a3f2-00000a1c'`); n != 12 {
		t.Errorf("the run's last batch number: got %d, want 12", n)
	}
	if n := count(t, app, `SELECT count(*) FROM sums`); n != 3 {
		t.Errorf("sum rows: got %d, want 3", n)
	}
	if n := count(t, app, `SELECT n FROM sums WHERE client = 'sh' AND server = 'procnto-smp-instr' AND type = 'open' AND result = 'ENOENT' AND total_us = 90 AND max_us = 9`); n != 36 {
		t.Errorf("the ENOENT row: n is %d, want 36", n)
	}
	if n := count(t, app, `SELECT count(*) FROM open_now WHERE client = 'demo_client' AND ctid = 1 AND server = 'demo_server' AND age_us = 2400000 AND received = 1`); n != 1 {
		t.Errorf("the blocked call: got %d, want 1", n)
	}
	if n := count(t, app, `SELECT count(*) FROM calls`); n != 2 {
		t.Errorf("calls: got %d, want 2", n)
	}
	// a call as the terminal would show it: the words under TYPE and RESULT, not codes
	if n := count(t, app, `SELECT count(*) FROM calls WHERE client = 'demo_client' AND ctid = 1 AND server = 'demo_server' AND stid = 1
		AND type = '0x200' AND result = 'ok' AND wait_us = 0 AND service_us = 51864 AND total_us = 51865`); n != 1 {
		t.Errorf("the call that worked: got %d, want 1", n)
	}
	// what the device did not know stays unknown: NULL, not 0
	if n := count(t, app, `SELECT count(*) FROM calls WHERE result = 'ETIMEDOUT' AND stid IS NULL AND wait_us IS NULL AND service_us IS NULL AND total_us = 100900`); n != 1 {
		t.Errorf("the call that timed out: got %d, want 1", n)
	}

	// the four batches the real msgscope made from the recorded trace t9a
	for i := 1; i <= 4; i++ {
		if code, answer := post(t, app, testdata(t, fmt.Sprintf("msgscope-t9a-%d.ndjson", i))); code != 200 || answer["repeat"] != nil {
			t.Fatalf("msgscope-t9a-%d: got %d %v", i, code, answer)
		}
	}
	if n := count(t, app, `SELECT sum(n) FROM sums s JOIN devices d ON d.id = s.device_id WHERE d.name = 'replay-t9a'`); n != 467 {
		t.Errorf("replay-t9a: the stored rows hold %d calls, the trace has 467", n)
	}
	if n := count(t, app, `SELECT count(*) FROM calls c JOIN devices d ON d.id = c.device_id WHERE d.name = 'replay-t9a' AND c.type = '0x200' AND c.result = 'ok'`); n != 5 {
		t.Errorf("replay-t9a: %d of the demo's calls in full, want 5", n)
	}
	if n := count(t, app, `SELECT count(*) FROM devices`); n != 2 {
		t.Errorf("devices: got %d, want 2", n)
	}
}

// Edge case: the answer to a batch is lost, so the device sends it again.
func TestIngestRepeatIsStoredOnce(t *testing.T) {
	app, _ := newApp(t)
	post(t, app, batch("car-1", "run-a", 5, 3))
	code, answer := post(t, app, batch("car-1", "run-a", 5, 3))
	if code != 200 || answer["ok"] != true || answer["repeat"] != true {
		t.Errorf("the same batch again: got %d %v, want 200 with repeat", code, answer) // 200: the device must stop sending it
	}
	if _, answer := post(t, app, batch("car-1", "run-a", 4, 3)); answer["repeat"] != true {
		t.Errorf("an older batch: got %v, want repeat", answer)
	}
	if n := count(t, app, `SELECT sum(n) FROM sums`); n != 3 {
		t.Errorf("stored calls: %d, want 3: a repeat must not be counted again", n)
	}
	if _, answer := post(t, app, batch("car-1", "run-a", 7, 4)); answer["repeat"] != nil { // 6 was dropped on the device: a gap is fine
		t.Errorf("a newer batch: got %v, want it stored", answer)
	}
	if n := count(t, app, `SELECT sum(n) FROM sums`); n != 7 {
		t.Errorf("stored calls: %d, want 7", n)
	}
}

// Step for step: two devices with the same name must not make the server
// count a batch twice. Rule NoDoubleCount.
func TestF1TwoDevicesOneName(t *testing.T) {
	app, _ := newApp(t)
	a1, b1 := batch("noname", "run-a", 1, 5), batch("noname", "run-b", 1, 7) // 1. two QEMU targets, both called "noname"
	post(t, app, a1)                                                         // 2. A's batch 1 is stored. Its answer is lost.
	if _, answer := post(t, app, b1); answer["repeat"] != nil {              // 3. B's batch 1: another run, so it is new
		t.Errorf("B's first batch: got %v, want it stored", answer)
	}
	_, answer := post(t, app, a1) // 4. A got no answer and sends batch 1 again
	if answer["repeat"] != true { // 5. it is compared with A's own run, not with the last run seen
		t.Errorf("A's batch again: got %v, want repeat", answer)
	}
	if n := count(t, app, `SELECT sum(n) FROM sums`); n != 12 { // 6. 5 + 7, not 5 + 7 + 5
		t.Errorf("stored calls: %d, want 12: A's batch was counted twice", n)
	}
	if n := count(t, app, `SELECT count(*) FROM runs`); n != 2 {
		t.Errorf("runs: %d, want 2", n)
	}
	if n := count(t, app, `SELECT count(*) FROM devices`); n != 1 {
		t.Errorf("devices: %d, want 1: they share a name", n)
	}
}

// Edge case: msgscope is restarted on a device.
func TestIngestNewRunStartsAtOne(t *testing.T) {
	app, _ := newApp(t)
	post(t, app, batch("car-1", "run-a", 40, 1))
	if _, answer := post(t, app, batch("car-1", "run-b", 1, 2)); answer["repeat"] != nil {
		t.Errorf("batch 1 of a new run: got %v, want it stored", answer)
	}
	if n := count(t, app, `SELECT sum(n) FROM sums`); n != 3 {
		t.Errorf("stored calls: %d, want 3", n)
	}
}

// Edge case: the server is restarted. What it knows of each run is in the file.
func TestIngestAfterServerRestart(t *testing.T) {
	path := filepath.Join(t.TempDir(), "test.db")
	app, _ := openApp(t, path)
	post(t, app, batch("car-1", "run-a", 3, 5))
	app.store.Close()

	app, _ = openApp(t, path)
	if _, answer := post(t, app, batch("car-1", "run-a", 3, 5)); answer["repeat"] != true {
		t.Errorf("the same batch after a restart: got %v, want repeat", answer)
	}
	if _, answer := post(t, app, batch("car-1", "run-a", 4, 2)); answer["repeat"] != nil {
		t.Errorf("the next batch after a restart: got %v, want it stored", answer)
	}
	if n := count(t, app, `SELECT sum(n) FROM sums`); n != 7 {
		t.Errorf("stored calls: %d, want 7", n)
	}
}

// Edge case: a batch the server will not take. 400 tells the device to drop it.
func TestIngestRefusesBadBatches(t *testing.T) {
	app, _ := newApp(t)
	cases := map[string]string{
		"not JSON":        "hello there\n",
		"empty":           "",
		"another version": `{"k":"hello","v":2,"device":"car-1","run":"r","seq":1}` + "\n",
		"no device name":  `{"k":"hello","v":1,"device":"","run":"r","seq":1}` + "\n",
		"over 1 MB":       batch("car-1", "r", 1, 1) + strings.Repeat(`{"k":"sum","client":"a","server":"b","type":"read","result":"ok","n":1,"total_us":1,"max_us":1}`+"\n", 12000),
		"half a good one": batch("car-1", "r", 1, 1) + `{"k":"sum","client":` + "\n",
	}
	for name, body := range cases {
		code, answer := post(t, app, body)
		if code != 400 || answer["ok"] != false || answer["error"] == nil || answer["error"] == "" {
			t.Errorf("%s: got %d %v, want 400 with an error", name, code, answer)
		}
	}
	if n := count(t, app, `SELECT (SELECT count(*) FROM devices) + (SELECT count(*) FROM sums) + (SELECT count(*) FROM runs)`); n != 0 {
		t.Errorf("a refused batch left %d rows behind", n) // also the good first part of "half a good one"
	}

	rec := httptest.NewRecorder()
	app.routes().ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/ingest", nil))
	if rec.Code != http.StatusMethodNotAllowed {
		t.Errorf("GET /ingest: got %d, want 405", rec.Code)
	}
}

// Edge case: a device's clock is wrong. Every row is stamped with the server's clock.
func TestIngestUsesTheServerClock(t *testing.T) {
	app, clock := newApp(t)
	post(t, app, testdata(t, "hand-made.ndjson"))
	at := noon.UnixMilli()

	if n := count(t, app, `SELECT count(*) FROM sums WHERE t = ?`, at); n != 3 {
		t.Errorf("sum rows stamped with the server's clock: %d, want 3", n)
	}
	if n := count(t, app, `SELECT count(*) FROM devices WHERE first_seen = ? AND last_seen = ?`, at, at); n != 1 {
		t.Errorf("the device's first and last seen: got %d rows, want 1", n)
	}
	// The batch ends at 8117.359560 s on the device's clock. Its two calls ended 10.000 s and 8.957 s
	// before that, so that is how long before arrival they are stamped.
	if n := count(t, app, `SELECT count(*) FROM calls WHERE t = ? AND result = 'ok'`, at-10000); n != 1 {
		t.Errorf("the first call's time: got %d rows at arrival minus 10 s, want 1", n)
	}
	if n := count(t, app, `SELECT count(*) FROM calls WHERE t = ? AND result = 'ETIMEDOUT'`, at-8957); n != 1 {
		t.Errorf("the second call's time: got %d rows at arrival minus 8.957 s, want 1", n)
	}

	clock.t = noon.Add(10 * time.Second) // the next batch, ten seconds later, with no blocked call
	post(t, app, `{"k":"hello","v":1,"device":"car-2","run":"6751a3f2-00000a1c","seq":13,"from_us":8117359560,"to_us":8127359560,"lost":4,"partial":2,"dropped_batches":1}`+"\n")
	if n := count(t, app, `SELECT count(*) FROM devices WHERE first_seen = ? AND last_seen = ? AND lost = 4 AND partial = 2 AND dropped_batches = 1`, at, at+10000); n != 1 {
		t.Errorf("after the next batch: first seen stays, last seen and the counts move: got %d rows, want 1", n)
	}
	if n := count(t, app, `SELECT count(*) FROM open_now`); n != 0 {
		t.Errorf("blocked calls after a batch that has none: %d, want 0", n) // the rows are replaced, not added to
	}
	if n := count(t, app, `SELECT last_seen FROM runs`); n != at+10000 {
		t.Errorf("the run's last seen: %d, want %d", n, at+10000)
	}
}

// A repeat still shows that the device is alive.
func TestIngestRepeatMovesLastSeen(t *testing.T) {
	app, clock := newApp(t)
	post(t, app, batch("car-1", "run-a", 1, 1))
	clock.t = noon.Add(30 * time.Second)
	post(t, app, batch("car-1", "run-a", 1, 1))
	if n := count(t, app, `SELECT last_seen FROM devices`); n != noon.Add(30*time.Second).UnixMilli() {
		t.Errorf("last seen after a repeat: %d, want the time of the repeat", n)
	}
}

// Review finding: counts so big that adding two of them overflows. One device
// that sent them made the lists answer 500 for everyone.
func TestIngestRefusesNumbersTooBigToAddUp(t *testing.T) {
	app, _ := newApp(t)
	huge := `{"k":"sum","client":"a","server":"b","type":"read","result":"ok","n":9223372036854775807,"total_us":9223372036854775807,"max_us":9223372036854775807}`
	for seq := 1; seq <= 2; seq++ {
		if code, answer := post(t, app, batchRows("car-1", "run-a", seq, huge)); code != 400 {
			t.Errorf("batch %d with a count of 2^63-1: got %d %v, want 400", seq, code, answer)
		}
	}
	post(t, app, batch("car-2", "run-a", 1, 9))
	for _, path := range []string{"/api/devices", "/api/fleet/pairs", "/api/devices/car-2"} {
		if code := get(t, app, path, nil); code != 200 {
			t.Errorf("GET %s after that: %d, want 200", path, code)
		}
	}
	// the biggest numbers a batch may hold are taken, twice over
	most := `{"k":"sum","client":"a","server":"b","type":"read","result":"ok","n":10000000000,"total_us":100000000000000,"max_us":100000000000000}`
	for seq := 1; seq <= 2; seq++ {
		if code, answer := post(t, app, batchRows("car-3", "run-a", seq, most)); code != 200 {
			t.Errorf("batch %d with the biggest numbers allowed: got %d %v, want 200", seq, code, answer)
		}
	}
	for _, path := range []string{"/api/devices", "/api/fleet/pairs", "/api/devices/car-3"} {
		if code := get(t, app, path, nil); code != 200 {
			t.Errorf("GET %s with the biggest numbers stored: %d, want 200", path, code)
		}
	}
}

// Review finding: a browser reads "." and ".." in an address as folders, so a
// device with such a name could never be opened on the page.
func TestIngestRefusesDotNames(t *testing.T) {
	app, _ := newApp(t)
	for _, name := range []string{".", ".."} {
		if code, answer := post(t, app, batch(name, "run-a", 1, 9)); code != 400 {
			t.Errorf("device %q: got %d %v, want 400", name, code, answer)
		}
	}
	if code, _ := post(t, app, batch("...", "run-a", 1, 9)); code != 200 { // any other name of dots is a name
		t.Errorf(`device "...": got %d, want 200`, code)
	}
}
