package main

import (
	"database/sql"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"net/url"
	"path/filepath"
	"testing"
	"time"
)

// GET a path and decode the JSON answer into `into`.
func get(t *testing.T, app *App, path string, into any) int {
	t.Helper()
	rec := httptest.NewRecorder()
	app.routes().ServeHTTP(rec, httptest.NewRequest(http.MethodGet, path, nil))
	if into != nil {
		if err := json.Unmarshal(rec.Body.Bytes(), into); err != nil {
			t.Fatalf("GET %s: the answer is not the JSON expected: %v\n%s", path, err, rec.Body.String())
		}
	}
	return rec.Code
}

// One batch with rows of the test's choosing. Each row: client, server, type, result, n, total_us, max_us.
func batchRows(device, run string, seq int, lines ...string) string {
	body := fmt.Sprintf(`{"k":"hello","v":1,"device":%q,"run":%q,"seq":%d,"from_us":0,"to_us":10000000,"release":"8.0.0","machine":"x86pc","lost":2,"partial":1,"dropped_batches":3}`+"\n", device, run, seq)
	for _, l := range lines {
		body += l + "\n"
	}
	return body
}

func sumLine(client, server, typ, result string, n, totalUs, maxUs int) string {
	return fmt.Sprintf(`{"k":"sum","client":%q,"server":%q,"type":%q,"result":%q,"n":%d,"total_us":%d,"max_us":%d}`, client, server, typ, result, n, totalUs, maxUs)
}

const openLine = `{"k":"open","client":"demo_client","ctid":1,"server":"demo_server","age_us":2400000,"received":true}`
const callLine = `{"k":"call","t":"x","end_us":9000000,"client":{"pid":1,"tid":1,"name":"demo_client"},"server":{"pid":2,"tid":null,"name":"demo_server"},"wait_us":null,"service_us":null,"total_us":100900,"result":"unblocked","show_type":"0x200","show_result":"ETIMEDOUT"}`

type devicesAnswer struct {
	NowMs   int64       `json:"now_ms"`
	Devices []DeviceRow `json:"devices"`
}

func byName(t *testing.T, rows []DeviceRow, name string) DeviceRow {
	t.Helper()
	for _, r := range rows {
		if r.Name == name {
			return r
		}
	}
	t.Fatalf("no device %q in %+v", name, rows)
	return DeviceRow{}
}

func TestDevicesList(t *testing.T) {
	app, _ := newApp(t)
	var a devicesAnswer
	if code := get(t, app, "/api/devices", &a); code != 200 || a.Devices == nil || len(a.Devices) != 0 {
		t.Fatalf("an empty server: got %d %+v, want 200 and an empty list (not null)", code, a)
	}

	post(t, app, batchRows("car-2", "run-a", 1,
		sumLine("demo_client", "demo_server", "0x200", "ok", 100, 5_000_000, 51_000),
		sumLine("demo_client", "demo_server", "0x200", "ETIMEDOUT", 10, 1_000_000, 101_000),
		sumLine("sh", "procnto-smp-instr", "open", "ENOENT", 10, 20, 9),
		sumLine("old", "trace", "-", "unblocked", 5, 500, 100),
		sumLine("old", "trace", "-", "status", 25, 500, 100),
		openLine))
	post(t, app, batchRows("car-1", "run-a", 1, sumLine("demo_client", "pipe", "write", "ok", 60, 6000, 149)))

	get(t, app, "/api/devices", &a)
	if a.NowMs != noon.UnixMilli() || len(a.Devices) != 2 {
		t.Fatalf("got now %d and %d devices", a.NowMs, len(a.Devices))
	}
	if a.Devices[0].Name != "car-2" { // the one with a blocked call comes first: worst on top
		t.Errorf("first device: %q, want car-2", a.Devices[0].Name)
	}
	d := byName(t, a.Devices, "car-2")
	if d.State != "online" || d.LastSeenMs != noon.UnixMilli() || d.Release == nil || *d.Release != "8.0.0" || d.Machine == nil || *d.Machine != "x86pc" {
		t.Errorf("car-2: %+v", d)
	}
	if d.CallsPerS != 150.0/60 { // 150 calls in the last minute
		t.Errorf("calls per second: %v, want %v", d.CallsPerS, 150.0/60)
	}
	// failed: an error name, or no reply. "ok", "reply" and "status" are not failures.
	// Nor is ENOENT: a path search on QNX gets that answer all the time (O3).
	if d.FailedShare == nil || *d.FailedShare != 15.0/150 {
		t.Errorf("failed share: %v, want %v", d.FailedShare, 15.0/150)
	}
	if d.WorstUs == nil || *d.WorstUs != 101_000 || d.WorstClient == nil || *d.WorstClient != "demo_client" || *d.WorstServer != "demo_server" || *d.WorstType != "0x200" {
		t.Errorf("worst call: %+v", d)
	}
	if d.BlockedNow != 1 || d.OldestBlockedUs == nil || *d.OldestBlockedUs != 2_400_000 {
		t.Errorf("blocked now: %d, oldest %v", d.BlockedNow, d.OldestBlockedUs)
	}
	if d.Lost != 2 || d.Partial != 1 || d.DroppedBatches != 3 || d.RunsActive != 1 {
		t.Errorf("counts: %+v", d)
	}
	d = byName(t, a.Devices, "car-1")
	if d.FailedShare == nil || *d.FailedShare != 0 || d.BlockedNow != 0 || d.OldestBlockedUs != nil || d.CallsPerS != 1 {
		t.Errorf("car-1: %+v", d)
	}
}

// Online, late and offline are worked out from when the device last sent. Nothing is stored.
func TestDeviceStateFollowsTheClock(t *testing.T) {
	app, clock := newApp(t)
	post(t, app, batchRows("car-1", "run-a", 1, sumLine("a", "b", "read", "ok", 60, 600, 10), openLine))
	state := func() DeviceRow {
		var a devicesAnswer
		get(t, app, "/api/devices", &a)
		return byName(t, a.Devices, "car-1")
	}
	for _, step := range []struct {
		after time.Duration
		want  string
	}{{0, "online"}, {29 * time.Second, "online"}, {30 * time.Second, "late"}, {4*time.Minute + 59*time.Second, "late"},
		{5 * time.Minute, "offline"}, {3 * time.Hour, "offline"}} {
		clock.t = noon.Add(step.after)
		if got := state().State; got != step.want {
			t.Errorf("%v after its last batch: %q, want %q", step.after, got, step.want)
		}
	}
	// An offline device: what it last said was blocked is old news, and so is its rate.
	if d := state(); d.BlockedNow != 0 || d.CallsPerS != 0 || d.FailedShare != nil || d.WorstUs != nil {
		t.Errorf("an offline device: %+v, want no blocked calls, no rate, no share, no worst call", d)
	}
	post(t, app, batchRows("car-1", "run-a", 2)) // it sends again
	if d := state(); d.State != "online" {
		t.Errorf("after a new batch: %q, want online", d.State)
	}
}

// Edge case: two devices with the same hostname. Both are stored, and the name is flagged.
func TestTwoRunsOneNameIsFlagged(t *testing.T) {
	app, clock := newApp(t)
	post(t, app, batchRows("noname", "run-a", 1))
	post(t, app, batchRows("noname", "run-b", 1))
	var a devicesAnswer
	get(t, app, "/api/devices", &a)
	if d := byName(t, a.Devices, "noname"); d.RunsActive != 2 {
		t.Errorf("two runs sending under one name: runs_active is %d, want 2", d.RunsActive)
	}
	clock.t = noon.Add(2 * time.Minute) // a restarted msgscope is not that: the old run has gone quiet
	post(t, app, batchRows("noname", "run-c", 1))
	get(t, app, "/api/devices", &a)
	if d := byName(t, a.Devices, "noname"); d.RunsActive != 1 {
		t.Errorf("one run left sending: runs_active is %d, want 1", d.RunsActive)
	}
}

// Edge case: msgscope is restarted on a device. For a minute both runs "sent lately",
// but one came after the other. Two devices that share a name send in turns.
func TestRestartIsNotTwoDevices(t *testing.T) {
	app, clock := newApp(t)
	runs := func() int64 {
		var a devicesAnswer
		get(t, app, "/api/devices", &a)
		return byName(t, a.Devices, "car-1").RunsActive
	}
	send := func(after time.Duration, run string, seq int) {
		clock.t = noon.Add(after)
		post(t, app, batchRows("car-1", run, seq))
	}
	send(0, "run-a", 1)
	send(10*time.Second, "run-a", 2)
	send(15*time.Second, "run-b", 1) // msgscope was stopped and started again
	if n := runs(); n != 1 {
		t.Errorf("after a restart: runs_active is %d, want 1", n)
	}
	send(25*time.Second, "run-b", 2)
	if n := runs(); n != 1 {
		t.Errorf("the new run goes on: runs_active is %d, want 1", n)
	}
	send(30*time.Second, "run-a", 3) // run-a is still there after all: it is another device
	if n := runs(); n != 2 {
		t.Errorf("two runs that send in turns: runs_active is %d, want 2", n)
	}
	send(31*time.Second, "run-c", 1) // and a third
	send(32*time.Second, "run-a", 4)
	if n := runs(); n != 3 {
		t.Errorf("three runs that send in turns: runs_active is %d, want 3", n)
	}
}

// An older data file has no runs.first_seen. It still opens, and its runs still count.
func TestStoreOpensAFileFromBeforeFirstSeen(t *testing.T) {
	path := filepath.Join(t.TempDir(), "old.db")
	old, err := sql.Open("sqlite", path)
	if err != nil {
		t.Fatal(err)
	}
	for _, q := range []string{
		`CREATE TABLE devices (id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, first_seen INTEGER NOT NULL, last_seen INTEGER NOT NULL,
			release TEXT, machine TEXT, lost INTEGER NOT NULL DEFAULT 0, partial INTEGER NOT NULL DEFAULT 0, dropped_batches INTEGER NOT NULL DEFAULT 0)`,
		`CREATE TABLE runs (device_id INTEGER NOT NULL, run TEXT NOT NULL, last_seq INTEGER NOT NULL, last_seen INTEGER NOT NULL, PRIMARY KEY (device_id, run))`,
		`INSERT INTO devices (id, name, first_seen, last_seen) VALUES (1, 'car-1', 5, ` + fmt.Sprint(noon.UnixMilli()) + `)`,
		`INSERT INTO runs VALUES (1, 'run-a', 7, ` + fmt.Sprint(noon.UnixMilli()) + `)`,
	} {
		if _, err := old.Exec(q); err != nil {
			t.Fatal(err)
		}
	}
	old.Close()

	app, _ := openApp(t, path)
	if n := count(t, app, `SELECT first_seen FROM runs WHERE run = 'run-a'`); n != noon.UnixMilli() {
		t.Errorf("the old run's first_seen: %d, want its last_seen", n)
	}
	if _, answer := post(t, app, batchRows("car-1", "run-a", 7)); answer["repeat"] != true { // what it knew of the run is kept
		t.Errorf("batch 7 of the old run again: %v, want repeat", answer)
	}
	post(t, app, batchRows("car-1", "run-a", 8))
	var a devicesAnswer
	get(t, app, "/api/devices", &a)
	if d := byName(t, a.Devices, "car-1"); d.RunsActive != 1 {
		t.Errorf("runs_active: %d, want 1", d.RunsActive)
	}
}

type detailAnswer struct {
	Device  DeviceRow `json:"device"`
	Minutes int       `json:"minutes"`
	Pairs   []struct {
		Client, Server, Type, Result string
		N                            int64
		AvgUs                        int64 `json:"avg_us"`
		MaxUs                        int64 `json:"max_us"`
	} `json:"pairs"`
	Open []struct {
		Client, Server string
		Ctid           int64
		AgeUs          int64 `json:"age_us"`
		Received       bool
	} `json:"open"`
	Calls []struct {
		TMs                          int64 `json:"t_ms"`
		Client, Server, Type, Result string
		Ctid, Stid                   *int64
		WaitUs                       *int64 `json:"wait_us"`
		ServiceUs                    *int64 `json:"service_us"`
		TotalUs                      int64  `json:"total_us"`
	} `json:"calls"`
}

func TestDeviceDetail(t *testing.T) {
	app, clock := newApp(t)
	clock.t = noon.Add(-20 * time.Minute) // a batch from 20 minutes ago...
	post(t, app, batchRows("car-2", "run-a", 1, sumLine("demo_client", "demo_server", "0x200", "ok", 1000, 9_000_000, 900_000)))
	clock.t = noon.Add(-10 * time.Second) // ...and two from just now
	post(t, app, batchRows("car-2", "run-a", 2, sumLine("demo_client", "demo_server", "0x200", "ok", 4, 200_000, 51_000),
		sumLine("demo_client", "demo_server", "0x200", "ETIMEDOUT", 1, 100_900, 100_900)))
	clock.t = noon
	post(t, app, batchRows("car-2", "run-a", 3, sumLine("demo_client", "demo_server", "0x200", "ok", 6, 310_000, 52_000), openLine, callLine))
	post(t, app, batchRows("car-1", "run-a", 1, sumLine("x", "y", "read", "ok", 99, 99, 9))) // another device: not in the answer

	var d detailAnswer
	if code := get(t, app, "/api/devices/car-2", &d); code != 200 {
		t.Fatalf("got %d", code)
	}
	if d.Device.Name != "car-2" || d.Device.State != "online" || d.Minutes != 15 {
		t.Errorf("device %+v, minutes %d", d.Device, d.Minutes)
	}
	if len(d.Pairs) != 2 { // the last 15 minutes: the batch of 20 minutes ago is not in it
		t.Fatalf("rows: %+v, want 2", d.Pairs)
	}
	if p := d.Pairs[0]; p.Result != "ETIMEDOUT" || p.N != 1 || p.MaxUs != 100_900 || p.AvgUs != 100_900 { // the slowest first
		t.Errorf("first row: %+v", p)
	}
	if p := d.Pairs[1]; p.Result != "ok" || p.N != 10 || p.AvgUs != 51_000 || p.MaxUs != 52_000 { // two batches added up
		t.Errorf("second row: %+v", p)
	}
	if len(d.Open) != 1 || d.Open[0].Client != "demo_client" || d.Open[0].AgeUs != 2_400_000 || !d.Open[0].Received {
		t.Errorf("blocked calls: %+v", d.Open)
	}
	if len(d.Calls) != 1 {
		t.Fatalf("calls: %+v, want 1", d.Calls)
	}
	c := d.Calls[0]
	if c.Client != "demo_client" || c.Server != "demo_server" || c.Type != "0x200" || c.Result != "ETIMEDOUT" || c.TotalUs != 100_900 {
		t.Errorf("the call: %+v", c)
	}
	if c.Stid != nil || c.WaitUs != nil || c.ServiceUs != nil || c.Ctid == nil || *c.Ctid != 1 || c.TMs != noon.UnixMilli()-1000 {
		t.Errorf("the call: what was not known must be null, and its time one second before arrival: %+v", c)
	}

	get(t, app, "/api/devices/car-2?minutes=60", &d) // a longer look back takes the old batch in
	if d.Minutes != 60 || len(d.Pairs) != 2 || d.Pairs[0].N != 1010 || d.Pairs[0].MaxUs != 900_000 {
		t.Errorf("60 minutes: %+v", d.Pairs)
	}
	var e map[string]any
	for _, bad := range []string{"0", "-5", "abc", "1441", "1.5"} {
		if code := get(t, app, "/api/devices/car-2?minutes="+bad, &e); code != 400 || e["error"] == nil {
			t.Errorf("minutes=%s: got %d %v, want 400 with an error", bad, code, e)
		}
	}

	// a device with no row in the window: empty lists, not null
	var q detailAnswer
	clock.t = noon.Add(3 * time.Hour)
	get(t, app, "/api/devices/car-1", &q)
	if q.Pairs == nil || q.Open == nil || q.Calls == nil || len(q.Pairs) != 0 {
		t.Errorf("an old device: pairs %v open %v calls %v, want empty lists", q.Pairs, q.Open, q.Calls)
	}
}

func TestUnknownDeviceIs404(t *testing.T) {
	app, _ := newApp(t)
	post(t, app, batchRows("my car/1", "run-a", 1))
	var e map[string]any
	if code := get(t, app, "/api/devices/nobody", &e); code != 404 || e["error"] == nil {
		t.Errorf("got %d %v, want 404 with an error", code, e)
	}
	var d detailAnswer
	if code := get(t, app, "/api/devices/"+url.PathEscape("my car/1"), &d); code != 200 || d.Device.Name != "my car/1" { // a name with a space and a slash
		t.Errorf("a name that needs escaping: got %d %+v", code, d.Device)
	}
	rec := httptest.NewRecorder()
	app.routes().ServeHTTP(rec, httptest.NewRequest(http.MethodPost, "/api/devices", nil))
	if rec.Code != http.StatusMethodNotAllowed {
		t.Errorf("POST /api/devices: got %d, want 405", rec.Code)
	}
	if code := get(t, app, "/api/nothing", nil); code != 404 {
		t.Errorf("GET /api/nothing: got %d, want 404", code)
	}
}

func TestFleetPairs(t *testing.T) {
	app, clock := newApp(t)
	post(t, app, batchRows("car-1", "r", 1, sumLine("demo_client", "demo_server", "0x200", "ok", 10, 500_000, 51_000)))
	post(t, app, batchRows("car-2", "r", 1, sumLine("demo_client", "demo_server", "0x200", "ok", 20, 2_000_000, 3_001_200),
		sumLine("demo_client", "demo_server", "0x200", "ETIMEDOUT", 14, 1_400_000, 101_200),
		sumLine("sh", "procnto-smp-instr", "open", "ENOENT", 7, 14, 9)))
	post(t, app, batchRows("car-3", "r", 1, sumLine("demo_client", "demo_server", "0x200", "ok", 6, 300_000, 50_900),
		sumLine("demo_client", "demo_server", "0x201", "ok", 1, 10, 10))) // another type: another row

	var a struct {
		Minutes int `json:"minutes"`
		Pairs   []struct {
			Client, Server, Type string
			Devices, N, Failed   int64
			AvgUs                int64 `json:"avg_us"`
			MaxUs                int64 `json:"max_us"`
		} `json:"pairs"`
	}
	if code := get(t, app, "/api/fleet/pairs", &a); code != 200 || a.Minutes != 15 || len(a.Pairs) != 3 {
		t.Fatalf("got %d, minutes %d, %d rows: %+v", code, a.Minutes, len(a.Pairs), a.Pairs)
	}
	p := a.Pairs[0] // the slowest first: all results of demo_client -> demo_server 0x200, on three devices
	if p.Client != "demo_client" || p.Server != "demo_server" || p.Type != "0x200" || p.Devices != 3 || p.N != 50 || p.Failed != 14 ||
		p.MaxUs != 3_001_200 || p.AvgUs != 4_200_000/50 {
		t.Errorf("first row: %+v", p)
	}
	if p := a.Pairs[2]; p.Type != "open" || p.Devices != 1 || p.N != 7 || p.Failed != 0 { // ENOENT is not a failure (O3)
		t.Errorf("last row: %+v", p)
	}
	clock.t = noon.Add(16 * time.Minute)
	get(t, app, "/api/fleet/pairs", &a)
	if a.Pairs == nil || len(a.Pairs) != 0 {
		t.Errorf("16 minutes later: %+v, want an empty list", a.Pairs)
	}
	get(t, app, "/api/fleet/pairs?minutes=30", &a)
	if len(a.Pairs) != 3 {
		t.Errorf("with minutes=30: %d rows, want 3", len(a.Pairs))
	}
	var e map[string]any
	if code := get(t, app, "/api/fleet/pairs?minutes=nope", &e); code != 400 {
		t.Errorf("minutes=nope: got %d, want 400", code)
	}
}
