package main

import (
	"os"
	"path/filepath"
	"testing"
	"time"
)

func TestStoreMakesItsTables(t *testing.T) {
	app, _ := newApp(t)
	for _, table := range []string{"devices", "runs", "sums", "calls", "open_now", "batches", "device_minutes", "fleet_minutes", "pair_devices"} {
		if n := count(t, app, `SELECT count(*) FROM sqlite_master WHERE type = 'table' AND name = ?`, table); n != 1 {
			t.Errorf("table %s: not there", table)
		}
	}
	var mode string
	if err := app.store.db.QueryRow(`PRAGMA journal_mode`).Scan(&mode); err != nil || mode != "wal" {
		t.Errorf("journal mode: %q (%v), want wal: the page must be able to read while a batch is written", mode, err)
	}
}

func TestStoreOpensAnExistingFile(t *testing.T) {
	path := filepath.Join(t.TempDir(), "test.db")
	app, _ := openApp(t, path)
	post(t, app, batch("car-1", "run-a", 1, 9))
	app.store.Close()

	app, _ = openApp(t, path) // making the tables again must not fail, and must not empty them
	if n := count(t, app, `SELECT sum(n) FROM sums`); n != 9 {
		t.Errorf("stored calls after opening the file again: %d, want 9", n)
	}
	if _, err := OpenStore(filepath.Join(t.TempDir(), "no", "such", "folder", "x.db")); err == nil {
		t.Error("a file in a folder that is not there: OpenStore took it")
	}
}

// ---- old rows. Summaries are kept for 30 days and single calls for 7.

const day = 24 * time.Hour

// One device with a batch that arrived `age` ago: one summary row and one call.
func batchAged(t *testing.T, app *App, clock *fakeClock, device string, seq int, age time.Duration) {
	t.Helper()
	was := clock.t
	clock.t = noon.Add(-age)
	body := batch(device, "run-a", seq, 1) +
		`{"k":"call","t":"x","end_us":10000000,"client":{"pid":1,"tid":1,"name":"a"},"server":{"pid":2,"tid":1,"name":"b"},"wait_us":1,"service_us":2,"total_us":3,"result":"reply","show_type":"read","show_result":"ok"}` + "\n"
	if code, answer := post(t, app, body); code != 200 {
		t.Fatalf("got %d %v", code, answer)
	}
	clock.t = was
}

func TestRetentionDeletesOldRows(t *testing.T) {
	app, clock := newApp(t)
	batchAged(t, app, clock, "car-1", 1, 31*day)
	batchAged(t, app, clock, "car-1", 2, 8*day)
	batchAged(t, app, clock, "car-1", 3, time.Hour)

	gone, err := app.deleteOld(30*day, 7*day)
	if err != nil {
		t.Fatal(err)
	}
	if gone.Sums != 1 || gone.Calls != 2 || gone.Devices != 0 {
		t.Errorf("deleted %+v, want 1 summary row (31 days old), 2 calls (31 and 8 days old), no device", gone)
	}
	if n := count(t, app, `SELECT count(*) FROM sums`); n != 2 {
		t.Errorf("summary rows left: %d, want 2", n)
	}
	if n := count(t, app, `SELECT count(*) FROM calls`); n != 1 {
		t.Errorf("calls left: %d, want 1", n)
	}
	// the totals of the deleted summary rows go with them
	if n := count(t, app, `SELECT count(*) FROM batches`); n != 2 {
		t.Errorf("batches left: %d, want 2", n)
	}
	if n := count(t, app, `SELECT count(*) FROM fleet_minutes`); n != 2 {
		t.Errorf("fleet minutes left: %d, want 2", n)
	}
	if n := count(t, app, `SELECT count(*) FROM device_minutes`); n != 2 {
		t.Errorf("device minutes left: %d, want 2", n)
	}
	if n := count(t, app, `SELECT count(*) FROM pair_devices`); n != 1 { // the device sent this pair an hour ago: it stays
		t.Errorf("pair_devices left: %d, want 1", n)
	}
}

func TestRetentionKeepsNewRows(t *testing.T) {
	app, clock := newApp(t)
	batchAged(t, app, clock, "car-1", 1, 29*day)
	batchAged(t, app, clock, "car-1", 2, 6*day)
	gone, err := app.deleteOld(30*day, 7*day)
	if err != nil {
		t.Fatal(err)
	}
	if gone.Sums != 0 || gone.Calls != 1 || gone.Devices != 0 { // the call of 29 days ago goes; nothing else
		t.Errorf("deleted %+v, want only the 29-day-old call", gone)
	}
	if n := count(t, app, `SELECT count(*) FROM sums`); n != 2 {
		t.Errorf("summary rows left: %d, want 2", n)
	}
}

func TestRetentionForgetsADeadDevice(t *testing.T) {
	app, clock := newApp(t)
	batchAged(t, app, clock, "gone-long-ago", 1, 40*day)
	batchAged(t, app, clock, "quiet-but-recent", 1, 31*day)
	batchAged(t, app, clock, "quiet-but-recent", 2, 2*day)
	batchAged(t, app, clock, "alive", 1, time.Minute)

	gone, err := app.deleteOld(30*day, 7*day)
	if err != nil {
		t.Fatal(err)
	}
	if gone.Devices != 1 {
		t.Errorf("devices deleted: %d, want 1", gone.Devices)
	}
	if n := count(t, app, `SELECT count(*) FROM devices WHERE name = 'gone-long-ago'`); n != 0 {
		t.Error("a device with no rows left, not heard from for 40 days, is still there")
	}
	if n := count(t, app, `SELECT count(*) FROM devices`); n != 2 {
		t.Errorf("devices left: %d, want 2", n)
	}
	if n := count(t, app, `SELECT count(*) FROM runs r WHERE NOT EXISTS (SELECT 1 FROM devices d WHERE d.id = r.device_id)`); n != 0 {
		t.Errorf("%d runs of a deleted device are left", n)
	}
	for _, table := range []string{"batches", "device_minutes", "pair_devices"} {
		if n := count(t, app, `SELECT count(*) FROM `+table+` x WHERE NOT EXISTS (SELECT 1 FROM devices d WHERE d.id = x.device_id)`); n != 0 {
			t.Errorf("%d rows of a deleted device are left in %s", n, table)
		}
	}
	if n := count(t, app, `SELECT count(*) FROM pair_devices`); n != 2 { // one each for the two devices that are left
		t.Errorf("pair_devices left: %d, want 2", n)
	}

	// And if it ever comes back, it is a new device: its old batch numbers are forgotten with it.
	if _, answer := post(t, app, batch("gone-long-ago", "run-a", 1, 1)); answer["repeat"] != nil {
		t.Errorf("a forgotten device sends again: got %v, want it stored", answer)
	}
}

// Review finding: with a short --keep-summaries, a pair's devices were deleted
// by the second while its minute of calls was kept whole. The fleet table
// then showed the pair "on 0 devices".
func TestRetentionKeepsAPairAndItsDevicesTogether(t *testing.T) {
	app, clock := newApp(t)
	clock.t = noon.Add(10 * time.Second) // in the minute 12:00
	post(t, app, batch("car-1", "run-a", 1, 9))
	clock.t = noon.Add(time.Hour + 30*time.Second) // an hour is kept: the limit falls at 12:00:30, inside that minute
	if _, err := app.deleteOld(time.Hour, time.Hour); err != nil {
		t.Fatal(err)
	}
	var f fleetAnswer
	get(t, app, "/api/fleet/pairs?minutes=120", &f)
	for _, p := range f.Pairs {
		if p.Devices == 0 {
			t.Errorf("a pair with %d calls on 0 devices: %+v", p.N, p)
		}
	}
}

// Review finding: a data file whose name has a #, a ? or a % in it.
func TestStoreTakesAnyFileName(t *testing.T) {
	for _, name := range []string{"fleet#2.db", "what?.db", "100%.db", "a b.db"} {
		path := filepath.Join(t.TempDir(), name)
		store, err := OpenStore(path)
		if err != nil {
			t.Errorf("%s: %v", name, err)
			continue
		}
		store.Close()
		if _, err := os.Stat(path); err != nil {
			t.Errorf("%s: the data file is not there under its name: %v", name, err)
		}
	}
}
