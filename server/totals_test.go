package main

import (
	"fmt"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"testing"
	"time"
)

// The totals the two lists read. With 500 devices the
// lists took seconds, because every request added up every summary row of the
// last 15 minutes. Now each batch also writes its totals, and the lists read those.

// Three devices with some history: car-1 with batches 20 minutes, 5 minutes and
// 10 seconds old, car-2 with one batch and a blocked call, car-3 with nothing to report.
func smallFleet(t *testing.T, app *App, clock *fakeClock) {
	t.Helper()
	clock.t = noon.Add(-20 * time.Minute)
	post(t, app, batchRows("car-1", "run-a", 1, sumLine("demo_client", "demo_server", "0x200", "ok", 1000, 9_000_000, 900_000)))
	clock.t = noon.Add(-5 * time.Minute)
	post(t, app, batchRows("car-1", "run-a", 2,
		sumLine("demo_client", "demo_server", "0x200", "ok", 10, 500_000, 51_000),
		sumLine("demo_client", "demo_server", "0x200", "ETIMEDOUT", 2, 200_000, 101_000),
		sumLine("sh", "procnto-smp-instr", "open", "ENOENT", 7, 14, 9)))
	clock.t = noon.Add(-10 * time.Second)
	post(t, app, batchRows("car-1", "run-a", 3, sumLine("demo_client", "demo_server", "0x200", "ok", 6, 300_000, 52_000)))
	post(t, app, batchRows("car-2", "run-a", 1, sumLine("demo_client", "demo_server", "0x200", "ok", 20, 2_000_000, 3_001_200), openLine))
	post(t, app, batchRows("car-3", "run-a", 1)) // a hello line and nothing else
	if _, answer := post(t, app, batchRows("car-1", "run-a", 3, sumLine("demo_client", "demo_server", "0x200", "ok", 6, 300_000, 52_000))); answer["repeat"] != true {
		t.Fatalf("the same batch again: %v, want a repeat", answer)
	}
	clock.t = noon
}

// The two lists as the server answers them, byte for byte.
func lists(t *testing.T, app *App) (devices, pairs string) {
	t.Helper()
	body := func(path string) string {
		rec := httptest.NewRecorder()
		app.routes().ServeHTTP(rec, httptest.NewRequest(http.MethodGet, path, nil))
		if rec.Code != 200 {
			t.Fatalf("GET %s: %d %s", path, rec.Code, rec.Body.String())
		}
		return rec.Body.String()
	}
	return body("/api/devices"), body("/api/fleet/pairs?minutes=30")
}

type fleetAnswer struct {
	Pairs []struct {
		Client, Server, Type string
		Devices, N, Failed   int64
		AvgUs                int64 `json:"avg_us"`
		MaxUs                int64 `json:"max_us"`
	} `json:"pairs"`
}

func TestListsReadTheTotals(t *testing.T) {
	app, clock := newApp(t)
	smallFleet(t, app, clock)

	var a devicesAnswer
	get(t, app, "/api/devices", &a)
	d := byName(t, a.Devices, "car-1")
	// the last minute holds one batch of 6 calls (the repeat is not counted twice); the worst call of 15 minutes is the timeout
	if d.CallsPerS != 6.0/60 || d.FailedShare == nil || *d.FailedShare != 0 || d.WorstUs == nil || *d.WorstUs != 101_000 ||
		*d.WorstClient != "demo_client" || *d.WorstServer != "demo_server" || *d.WorstType != "0x200" {
		t.Errorf("car-1: %+v", d)
	}
	if d := byName(t, a.Devices, "car-3"); d.State != "online" || d.CallsPerS != 0 || d.FailedShare != nil || d.WorstUs != nil || d.WorstClient != nil {
		t.Errorf("car-3 sent no calls: %+v", d)
	}
	var f fleetAnswer
	get(t, app, "/api/fleet/pairs", &f)
	if len(f.Pairs) != 2 {
		t.Fatalf("fleet rows of 15 minutes: %+v, want 2", f.Pairs)
	}
	if p := f.Pairs[0]; p.Type != "0x200" || p.Devices != 2 || p.N != 38 || p.Failed != 2 || p.MaxUs != 3_001_200 || p.AvgUs != 3_000_000/38 {
		t.Errorf("demo_client -> demo_server over 15 minutes: %+v", p)
	}
	if p := f.Pairs[1]; p.Type != "open" || p.Devices != 1 || p.N != 7 || p.Failed != 0 {
		t.Errorf("sh -> procnto over 15 minutes: %+v", p)
	}
	get(t, app, "/api/fleet/pairs?minutes=30", &f)
	if p := f.Pairs[0]; p.Devices != 2 || p.N != 1038 || p.MaxUs != 3_001_200 {
		t.Errorf("demo_client -> demo_server over 30 minutes: %+v", p)
	}

	// The lists do not read the summary rows: with those gone, they say the same.
	devices, pairs := lists(t, app)
	if _, err := app.store.db.Exec(`DELETE FROM sums`); err != nil {
		t.Fatal(err)
	}
	devicesAfter, pairsAfter := lists(t, app)
	if devicesAfter != devices {
		t.Errorf("the device list read the summary rows.\nwith them:    %s\nwithout them: %s", devices, devicesAfter)
	}
	if pairsAfter != pairs {
		t.Errorf("the fleet table read the summary rows.\nwith them:    %s\nwithout them: %s", pairs, pairsAfter)
	}
}

// The fleet table counts whole minutes: "the last 15 minutes" starts at the
// start of the minute that was 15 minutes ago.
func TestFleetPairsCountsWholeMinutes(t *testing.T) {
	app, clock := newApp(t)
	clock.t = noon.Add(10 * time.Second) // in the minute 12:00
	post(t, app, batch("car-1", "run-a", 1, 9))

	var f fleetAnswer
	clock.t = noon.Add(15*time.Minute + 40*time.Second) // 15 minutes ago was 12:00:40, in the same minute
	get(t, app, "/api/fleet/pairs", &f)
	if len(f.Pairs) != 1 || f.Pairs[0].N != 9 || f.Pairs[0].Devices != 1 {
		t.Errorf("15:40 later: %+v, want the batch still counted", f.Pairs)
	}
	clock.t = noon.Add(16 * time.Minute) // 15 minutes ago was 12:01:00
	get(t, app, "/api/fleet/pairs", &f)
	if len(f.Pairs) != 0 {
		t.Errorf("16:00 later: %+v, want nothing", f.Pairs)
	}
}

// A device's worst call counts whole minutes too, as the fleet table does.
func TestWorstCallCountsWholeMinutes(t *testing.T) {
	app, clock := newApp(t)
	clock.t = noon.Add(10 * time.Second) // in the minute 12:00
	post(t, app, batchRows("car-1", "run-a", 1, sumLine("demo_client", "demo_server", "0x200", "ok", 1, 900_000, 900_000)))
	clock.t = noon.Add(15*time.Minute + 30*time.Second) // the device still sends: a quick call
	post(t, app, batchRows("car-1", "run-a", 2, sumLine("sh", "pipe", "write", "ok", 1, 40, 40)))

	var a devicesAnswer
	clock.t = noon.Add(15*time.Minute + 40*time.Second) // 15 minutes ago was 12:00:40, in the same minute as the slow call
	get(t, app, "/api/devices", &a)
	if d := byName(t, a.Devices, "car-1"); d.WorstUs == nil || *d.WorstUs != 900_000 || *d.WorstClient != "demo_client" || *d.WorstType != "0x200" {
		t.Errorf("15:40 later: worst %+v, want the slow call still counted", d)
	}
	var one detailAnswer
	get(t, app, "/api/devices/car-1", &one) // the device's own page says the same
	if d := one.Device; d.WorstUs == nil || *d.WorstUs != 900_000 || *d.WorstServer != "demo_server" {
		t.Errorf("15:40 later, the device alone: worst %+v, want the slow call still counted", d)
	}
	clock.t = noon.Add(16 * time.Minute) // 15 minutes ago was 12:01:00
	get(t, app, "/api/devices", &a)
	if d := byName(t, a.Devices, "car-1"); d.WorstUs == nil || *d.WorstUs != 40 || *d.WorstClient != "sh" {
		t.Errorf("16:00 later: worst %+v, want the quick call", d)
	}
}

// An older data file has summary rows and no totals. It gets them when it is opened.
func TestStoreFillsTheTotalsOfAnOldFile(t *testing.T) {
	path := filepath.Join(t.TempDir(), "old.db")
	app, clock := openApp(t, path)
	smallFleet(t, app, clock)
	devices, pairs := lists(t, app)
	for _, table := range []string{"batches", "device_minutes", "fleet_minutes", "pair_devices"} {
		if _, err := app.store.db.Exec(`DROP TABLE IF EXISTS ` + table); err != nil {
			t.Fatal(err)
		}
	}
	app.store.Close()

	app, _ = openApp(t, path)
	if n := count(t, app, `SELECT count(*) FROM batches`); n != 4 { // car-3's batch had no rows: nothing tells of it
		t.Errorf("batches made from the summary rows: %d, want 4", n)
	}
	devicesAfter, pairsAfter := lists(t, app)
	if devicesAfter != devices {
		t.Errorf("the device list differs.\nbefore: %s\nafter:  %s", devices, devicesAfter)
	}
	if pairsAfter != pairs {
		t.Errorf("the fleet table differs.\nbefore: %s\nafter:  %s", pairs, pairsAfter)
	}

	// And it is done once: opening the file again adds nothing.
	app.store.Close()
	app, _ = openApp(t, path)
	if n := count(t, app, `SELECT count(*) FROM batches`); n != 4 {
		t.Errorf("batches after opening the file a second time: %d, want 4", n)
	}
	if n := count(t, app, `SELECT sum(n) FROM fleet_minutes`); n != 1045 {
		t.Errorf("calls in fleet_minutes after opening the file a second time: %d, want 1045", n)
	}
	if n := count(t, app, `SELECT count(*) FROM device_minutes`); n != 4 { // car-1 in three minutes, car-2 in one
		t.Errorf("device minutes after opening the file a second time: %d, want 4", n)
	}
}

// Review finding: nothing tested that a device's worst call of a minute stays
// when a later batch of the same minute has only quicker calls. With a batch
// every 10 seconds that is the usual case.
func TestWorstCallOfAMinuteIsKept(t *testing.T) {
	app, clock := newApp(t)
	clock.t = noon.Add(10 * time.Second)
	post(t, app, batchRows("car-1", "run-a", 1, sumLine("demo_client", "demo_server", "0x200", "ok", 1, 900_000, 900_000)))
	clock.t = noon.Add(20 * time.Second) // the same minute, a quicker call
	post(t, app, batchRows("car-1", "run-a", 2, sumLine("sh", "pipe", "write", "ok", 1, 40, 40)))
	clock.t = noon.Add(30 * time.Second) // and a slower one
	post(t, app, batchRows("car-1", "run-a", 3, sumLine("sh", "devc-pty", "read", "ok", 1, 950_000, 950_000)))
	clock.t = noon.Add(40 * time.Second)
	post(t, app, batchRows("car-1", "run-a", 4, sumLine("sh", "pipe", "write", "ok", 1, 50, 50)))

	var a devicesAnswer
	get(t, app, "/api/devices", &a)
	if d := byName(t, a.Devices, "car-1"); d.WorstUs == nil || *d.WorstUs != 950_000 || *d.WorstClient != "sh" || *d.WorstServer != "devc-pty" || *d.WorstType != "read" {
		t.Errorf("worst call: %+v, want the 950 ms read", d)
	}
	if n := count(t, app, `SELECT count(*) FROM device_minutes`); n != 1 {
		t.Errorf("device minutes: %d, want 1", n)
	}
}

// Review finding: a batch may hold 1,000 summary rows, and they are written
// 100 to a statement. No test had more than 80.
func TestIngestStoresABatchOfManyRows(t *testing.T) {
	app, _ := newApp(t)
	lines := []string{}
	for i := 0; i < 250; i++ { // 125 pairs, each with an "ok" row and an "EAGAIN" row
		result := []string{"ok", "EAGAIN"}[i%2]
		lines = append(lines, sumLine(fmt.Sprint("client-", i/2), "server", "read", result, 2, 100, 10+i))
	}
	if code, answer := post(t, app, batchRows("car-1", "run-a", 1, lines...)); code != 200 {
		t.Fatalf("got %d %v", code, answer)
	}
	for query, want := range map[string]int64{
		`SELECT count(*) FROM sums`:                             250,
		`SELECT sum(n) FROM sums`:                               500,
		`SELECT count(*) FROM fleet_minutes`:                    125,
		`SELECT sum(n) FROM fleet_minutes`:                      500,
		`SELECT sum(failed) FROM fleet_minutes`:                 250,
		`SELECT count(*) FROM pair_devices`:                     125,
		`SELECT calls FROM batches`:                             500,
		`SELECT failed FROM batches`:                            250,
		`SELECT worst_us FROM device_minutes`:                   259,
		`SELECT count(DISTINCT client) FROM fleet_minutes`:      125,
		`SELECT max(max_us) FROM fleet_minutes`:                 259,
		`SELECT count(*) FROM sums WHERE client = 'client-124'`: 2,
	} {
		if n := count(t, app, query); n != want {
			t.Errorf("%s: %d, want %d", query, n, want)
		}
	}
}
