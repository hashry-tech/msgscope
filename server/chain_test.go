package main

import (
	"database/sql"
	"fmt"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

// Chains and deadlocks in the store and in the API.

// A call line with its chain keys. parent 0 is a top call. opts: "guess", "handed".
func chainCall(id, parent, root int64, client, server string, endUs, totalUs int64, opts ...string) string {
	p := "null"
	if parent != 0 {
		p = fmt.Sprint(parent)
	}
	has := func(o string) bool { return strings.Contains(strings.Join(opts, " "), o) }
	return fmt.Sprintf(`{"k":"call","t":"x","end_us":%d,"client":{"pid":1,"tid":1,"name":%q},"server":{"pid":2,"tid":1,"name":%q},`+
		`"wait_us":1,"service_us":%d,"total_us":%d,"result":"reply","id":%d,"parent":%s,"root":%d,"guess":%v,"handed":%v,"show_type":"0x200","show_result":"ok"}`,
		endUs, client, server, totalUs-1, totalUs, id, p, root, has("guess"), has("handed"))
}

type treeAnswer struct {
	Device DeviceRow `json:"device"`
	Open   []OpenRow `json:"open"`
	Calls  []CallRow `json:"calls"`
}

func deviceTrees(t *testing.T, app *App, name string) treeAnswer {
	t.Helper()
	var a treeAnswer
	if code := get(t, app, "/api/devices/"+name, &a); code != 200 {
		t.Fatalf("GET /api/devices/%s: %d", name, code)
	}
	return a
}

// "client>server@depth" for each row, in order.
func shape(calls []CallRow) string {
	parts := []string{}
	for _, c := range calls {
		parts = append(parts, fmt.Sprintf("%s>%s@%d", c.Client, c.Server, c.Depth))
	}
	return strings.Join(parts, " ")
}

// The store's own number of a device: Chain() takes it, and the API does not show it.
func deviceID(t *testing.T, app *App, name string) int64 {
	t.Helper()
	rows, err := app.store.Devices(app.now().UnixMilli(), app.cfg, name)
	if err != nil || len(rows) != 1 {
		t.Fatalf("device %q: %d rows (%v)", name, len(rows), err)
	}
	return rows[0].id
}

func mustPost(t *testing.T, app *App, body string) {
	t.Helper()
	if code, answer := post(t, app, body); code != 200 {
		t.Fatalf("POST /ingest: %d %v", code, answer)
	}
}

// ---- the data file

// The tables of the release before chains, with one device, one call and one blocked call.
var oldSchema = []string{
	`CREATE TABLE devices (id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, first_seen INTEGER NOT NULL, last_seen INTEGER NOT NULL,
		release TEXT, machine TEXT, lost INTEGER NOT NULL DEFAULT 0, partial INTEGER NOT NULL DEFAULT 0, dropped_batches INTEGER NOT NULL DEFAULT 0)`,
	`CREATE TABLE runs (device_id INTEGER NOT NULL, run TEXT NOT NULL, last_seq INTEGER NOT NULL, last_seen INTEGER NOT NULL,
		first_seen INTEGER NOT NULL DEFAULT 0, PRIMARY KEY (device_id, run))`,
	`CREATE TABLE calls (device_id INTEGER NOT NULL, t INTEGER NOT NULL, client TEXT NOT NULL, ctid INTEGER, server TEXT NOT NULL, stid INTEGER,
		type TEXT NOT NULL, result TEXT NOT NULL, wait_us INTEGER, service_us INTEGER, total_us INTEGER NOT NULL)`,
	`CREATE TABLE open_now (device_id INTEGER NOT NULL, client TEXT NOT NULL, ctid INTEGER NOT NULL, server TEXT NOT NULL,
		age_us INTEGER NOT NULL, received INTEGER NOT NULL)`,
}

func TestOldDataFileGetsChainColumns(t *testing.T) { // edge case: an old msgscope.db is opened by the new server
	path := filepath.Join(t.TempDir(), "old.db")
	old, err := sql.Open("sqlite", path)
	if err != nil {
		t.Fatal(err)
	}
	now := fmt.Sprint(noon.UnixMilli())
	for _, q := range append(oldSchema,
		`INSERT INTO devices (id, name, first_seen, last_seen) VALUES (1, 'car-1', 5, `+now+`)`,
		`INSERT INTO runs VALUES (1, 'run-a', 7, `+now+`, `+now+`)`,
		`INSERT INTO calls VALUES (1, `+now+`, 'demo_client', 1, 'demo_server', 1, '0x200', 'ok', 2000, 50000, 52000)`,
		`INSERT INTO open_now VALUES (1, 'demo_client', 1, 'demo_server', 2400000, 1)`) {
		if _, err := old.Exec(q); err != nil {
			t.Fatal(err)
		}
	}
	old.Close()

	app, _ := openApp(t, path)
	for table, columns := range map[string][]string{
		"calls":    {"run", "call_id", "parent_id", "root_id", "guess", "handed"},
		"open_now": {"stid", "call_id", "parent_id", "deadlock"},
	} {
		for _, c := range columns {
			if n := count(t, app, `SELECT count(*) FROM pragma_table_info(?) WHERE name = ?`, table, c); n != 1 {
				t.Errorf("%s.%s: not added", table, c)
			}
		}
	}
	if n := count(t, app, `SELECT count(*) FROM sqlite_master WHERE type = 'index' AND name IN ('calls_run_id', 'calls_run_root')`); n != 2 {
		t.Errorf("the two indexes for trees: %d there, want 2", n)
	}

	a := deviceTrees(t, app, "car-1") // the old rows are listed as before
	if len(a.Calls) != 1 || a.Calls[0].TotalUs != 52000 || a.Calls[0].Depth != 0 || a.Calls[0].Guess || a.Calls[0].Share != nil || a.Calls[0].ID == 0 {
		t.Errorf("the old call: %+v", a.Calls)
	}
	if len(a.Open) != 1 || a.Open[0].AgeUs != 2400000 || a.Open[0].Deadlock != 0 || a.Open[0].Stid != nil || a.Device.Deadlocked != 0 {
		t.Errorf("the old blocked call: %+v, deadlocked %d", a.Open, a.Device.Deadlocked)
	}

	// and new rows with links go in next to them
	mustPost(t, app, batchRows("car-1", "run-b", 1, chainCall(2, 1, 1, "b", "c", 9_000_000, 3000), chainCall(1, 0, 1, "a", "b", 9_500_000, 20000)))
	// (the old call ended at noon, the new ones a second before their batch arrived: it is still the newest)
	if got := shape(deviceTrees(t, app, "car-1").Calls); got != "demo_client>demo_server@0 a>b@0 b>c@1" {
		t.Errorf("after a new batch: %s", got)
	}
}

func TestSchemaTwiceIsFine(t *testing.T) {
	path := filepath.Join(t.TempDir(), "test.db")
	for i := 0; i < 3; i++ { // the columns are added once, and opening again changes nothing
		store, err := OpenStore(path)
		if err != nil {
			t.Fatalf("opening the file for the %d. time: %v", i+1, err)
		}
		var n int
		if err := store.db.QueryRow(`SELECT count(*) FROM pragma_table_info('calls')`).Scan(&n); err != nil || n != 17 {
			t.Errorf("calls has %d columns (%v), want 17", n, err)
		}
		if err := store.db.QueryRow(`SELECT count(*) FROM pragma_table_info('open_now')`).Scan(&n); err != nil || n != 10 {
			t.Errorf("open_now has %d columns (%v), want 10", n, err)
		}
		store.Close()
	}
}

// ---- storing

// The batches the real msgscope made from the recorded traces t15a (a chain) and t15b (a deadlock).
func TestIngestStoresTheLinks(t *testing.T) {
	app, _ := newApp(t)
	mustPost(t, app, testdata(t, "chain.ndjson"))
	if n := count(t, app, `SELECT count(*) FROM calls`); n != 11 {
		t.Fatalf("stored calls: %d, want the 11 of the batch", n)
	}
	if n := count(t, app, `SELECT count(*) FROM calls WHERE call_id IS NOT NULL AND root_id IS NOT NULL AND run = '6b171e69-0000411d-e462cd1a'`); n != 11 {
		t.Errorf("calls with their id, their top call and their run: %d, want 11", n)
	}
	if n := count(t, app, `SELECT count(*) FROM calls WHERE parent_id IS NOT NULL`); n != 5 {
		t.Errorf("calls made inside another: %d, want the relay's 5", n)
	}
	if n := count(t, app, `SELECT count(*) FROM calls c WHERE parent_id IS NOT NULL AND client = 'demo_relay' AND guess = 0 AND handed = 0
		AND EXISTS (SELECT 1 FROM calls p WHERE p.run = c.run AND p.call_id = c.parent_id AND p.client = 'demo_client' AND p.parent_id IS NULL)`); n != 5 {
		t.Errorf("relay calls whose parent is the client's call: %d, want 5", n)
	}

	mustPost(t, app, testdata(t, "deadlock.ndjson"))
	if n := count(t, app, `SELECT count(*) FROM open_now WHERE deadlock = 1 AND call_id IS NOT NULL`); n != 3 {
		t.Errorf("blocked calls in deadlock 1: %d, want 3", n)
	}
	if n := count(t, app, `SELECT count(*) FROM open_now WHERE client = 'demo_relay' AND stid = 1 AND parent_id = (SELECT call_id FROM open_now WHERE client = 'demo_client')`); n != 1 {
		t.Errorf("the relay's blocked call, with its server thread and its parent: %d, want 1", n)
	}
	if n := count(t, app, `SELECT count(*) FROM open_now WHERE client = 'demo_server' AND stid IS NULL`); n != 1 {
		t.Errorf("the server's call that nobody took: %d rows with no server thread, want 1", n)
	}
}

func TestIngestBatchWithoutLinks(t *testing.T) { // edge case: an older msgscope sends to the new server
	app, _ := newApp(t)
	for i := 1; i <= 4; i++ {
		mustPost(t, app, testdata(t, fmt.Sprintf("msgscope-t9a-%d.ndjson", i)))
	}
	if n := count(t, app, `SELECT count(*) FROM calls`); n == 0 {
		t.Fatal("no call stored")
	}
	if n := count(t, app, `SELECT count(*) FROM calls WHERE run IS NOT NULL OR call_id IS NOT NULL OR parent_id IS NOT NULL OR root_id IS NOT NULL OR guess IS NOT NULL OR handed IS NOT NULL`); n != 0 {
		t.Errorf("%d calls of an older msgscope got a link from nowhere", n)
	}
}

// ---- trees

func TestCallsComeAsTrees(t *testing.T) {
	app, _ := newApp(t)
	mustPost(t, app, testdata(t, "chain.ndjson"))
	calls := deviceTrees(t, app, "replay-t15a").Calls
	if len(calls) != 11 {
		t.Fatalf("got %d rows, want 11", len(calls))
	}
	trees, seen := 0, map[int64]bool{}
	for i, c := range calls {
		if c.ID == 0 || seen[c.ID] {
			t.Errorf("row %d: id %d is 0 or was there before", i, c.ID)
		}
		seen[c.ID] = true
		if c.Client == "demo_client" && c.Server == "demo_relay" {
			trees++
			if c.Depth != 0 || i+1 >= len(calls) || calls[i+1].Client != "demo_relay" || calls[i+1].Server != "demo_server" || calls[i+1].Depth != 1 {
				t.Errorf("row %d: the client's call is not followed by the relay's call inside it: %s", i, shape(calls))
			}
		}
		if c.Depth == 0 && i > 0 && calls[i-1].Depth == 0 && c.TMs > calls[i-1].TMs {
			t.Errorf("row %d: top calls are not newest first", i)
		}
	}
	if trees != 5 {
		t.Errorf("%d trees of the demo, want 5", trees)
	}

	// A tree three deep with two calls side by side. Its lines arrive in the order the calls ended.
	app, _ = newApp(t)
	mustPost(t, app, batchRows("car-1", "run-a", 1,
		chainCall(3, 2, 1, "c", "d", 3_000_000, 1000),
		chainCall(4, 1, 1, "b", "e", 5_000_000, 2000),
		chainCall(2, 1, 1, "b", "c", 4_000_000, 3000),
		chainCall(1, 0, 1, "a", "b", 6_000_000, 9000),
		chainCall(9, 0, 9, "x", "y", 7_000_000, 50000))) // a newer call of its own
	if got := shape(deviceTrees(t, app, "car-1").Calls); got != "x>y@0 a>b@0 b>c@1 c>d@2 b>e@1" {
		t.Errorf("got %s", got) // each call after the one it was made inside; side by side: in the order they began
	}
}

func TestCallsOwnTimeAndShare(t *testing.T) {
	app, _ := newApp(t)
	mustPost(t, app, testdata(t, "chain.ndjson"))
	calls := deviceTrees(t, app, "replay-t15a").Calls
	for i, c := range calls {
		switch {
		case c.Client == "demo_client":
			in := calls[i+1]
			if c.OwnUs != c.TotalUs-in.TotalUs || c.OwnUs < 10_000 || c.OwnUs > 12_000 { // the relay's --work-ms 10
				t.Errorf("the client's call: own %d us of %d, the call inside took %d", c.OwnUs, c.TotalUs, in.TotalUs)
			}
			if c.Share == nil || in.Share == nil || *c.Share < 0.15 || *c.Share > 0.19 || *in.Share < 0.81 || *in.Share > 0.85 {
				t.Errorf("shares: %v and %v, want about 0.17 and 0.83", c.Share, in.Share)
			}
			if in.OwnUs != in.TotalUs {
				t.Errorf("the relay's call has nothing inside it: own %d, total %d", in.OwnUs, in.TotalUs)
			}
		case c.Client == "tracelogger": // a call with no tree
			if c.Share != nil || c.OwnUs != c.TotalUs || c.Depth != 0 {
				t.Errorf("a single call: %+v", c)
			}
		}
	}

	// own time is never below 0: the top call timed out while the call inside it ran on
	app, _ = newApp(t)
	mustPost(t, app, batchRows("car-1", "run-a", 1, chainCall(2, 1, 1, "b", "c", 9_000_000, 300_000), chainCall(1, 0, 1, "a", "b", 8_000_000, 100_000)))
	calls = deviceTrees(t, app, "car-1").Calls
	if len(calls) != 2 || calls[0].OwnUs != 0 || calls[0].Share == nil || *calls[0].Share != 0 || calls[1].OwnUs != 300_000 {
		t.Errorf("got %+v", calls)
	}
}

func TestCallsHandedParentMakesGuesses(t *testing.T) { // F1: another thread answered the call these were made inside
	app, _ := newApp(t)
	mustPost(t, app, batchRows("car-1", "run-a", 1,
		chainCall(3, 2, 1, "c", "d", 3_000_000, 1000),         // inside call 2, which was not handed: sure
		chainCall(2, 1, 1, "b", "c", 4_000_000, 3000),         // inside call 1, which was handed: a guess, whatever it says
		chainCall(5, 1, 1, "b", "f", 4_500_000, 500, "guess"), // the device itself was not sure
		chainCall(1, 0, 1, "a", "b", 6_000_000, 9000, "handed")))
	calls := deviceTrees(t, app, "car-1").Calls
	if got := shape(calls); got != "a>b@0 b>c@1 c>d@2 b>f@1" {
		t.Fatalf("got %s", got)
	}
	if calls[0].Guess || !calls[1].Guess || calls[2].Guess || !calls[3].Guess {
		t.Errorf("guess: %v %v %v %v, want false true false true", calls[0].Guess, calls[1].Guess, calls[2].Guess, calls[3].Guess)
	}
}

func TestCallsOrphanShowsAsTop(t *testing.T) { // a stored call: top for want of its tree
	app, clock := newApp(t)
	// a call whose top call never came: its top call ended first, or was cut from a big tree
	mustPost(t, app, batchRows("car-1", "run-a", 1, chainCall(8, 7, 7, "b", "c", 9_000_000, 30_000)))
	calls := deviceTrees(t, app, "car-1").Calls
	if len(calls) != 1 || calls[0].Depth != 0 || calls[0].Share != nil || calls[0].Guess {
		t.Fatalf("a call with no top call stored: %+v", calls)
	}

	// a call whose parent is missing, but whose top call is there: it hangs under the top call
	mustPost(t, app, batchRows("car-1", "run-a", 2, chainCall(23, 22, 21, "c", "d", 9_000_000, 4000), chainCall(21, 0, 21, "a", "b", 9_500_000, 20_000)))
	if got := shape(deviceTrees(t, app, "car-1").Calls); got != "a>b@0 c>d@1 b>c@0" {
		t.Errorf("got %s", got)
	}

	// edge case: the top row is deleted for its age before the rows inside it
	app, clock = newApp(t)
	clock.t = noon.Add(-8 * day)
	mustPost(t, app, batchRows("car-2", "run-a", 1, chainCall(1, 0, 1, "a", "b", 9_000_000, 20_000)))
	clock.t = noon.Add(-6 * day)
	mustPost(t, app, batchRows("car-2", "run-a", 2, chainCall(2, 1, 1, "b", "c", 9_000_000, 15_000)))
	clock.t = noon
	if got := shape(deviceTrees(t, app, "car-2").Calls); got != "a>b@0 b>c@1" {
		t.Fatalf("before the clean-up: %s", got)
	}
	if _, err := app.deleteOld(30*day, 7*day); err != nil {
		t.Fatal(err)
	}
	if got := shape(deviceTrees(t, app, "car-2").Calls); got != "b>c@0" {
		t.Errorf("after the clean-up: %s, want the call inside as a top row", got)
	}
}

func TestCallsOldRowsAreSingle(t *testing.T) { // a stored call: single
	app, _ := newApp(t)
	mustPost(t, app, batchRows("car-1", "run-a", 1, callLine, callLine))
	calls := deviceTrees(t, app, "car-1").Calls
	if len(calls) != 2 {
		t.Fatalf("got %d rows, want 2", len(calls))
	}
	for _, c := range calls {
		if c.Depth != 0 || c.Guess || c.Share != nil || c.OwnUs != c.TotalUs || c.ID == 0 {
			t.Errorf("a call with no id: %+v", c)
		}
	}
}

func TestCallsTwoRunsDoNotMix(t *testing.T) { // edge case: msgscope restarts on a device, and its ids start at 1 again
	app, _ := newApp(t)
	mustPost(t, app, batchRows("car-1", "run-a", 1, chainCall(2, 1, 1, "b", "first", 3_000_000, 1000), chainCall(1, 0, 1, "a", "b", 4_000_000, 20_000)))
	mustPost(t, app, batchRows("car-1", "run-b", 1, chainCall(2, 1, 1, "b", "second", 8_000_000, 2000), chainCall(1, 0, 1, "a", "b", 9_000_000, 30_000)))
	calls := deviceTrees(t, app, "car-1").Calls
	if got := shape(calls); got != "a>b@0 b>second@1 a>b@0 b>first@1" {
		t.Fatalf("got %s", got)
	}
	if calls[0].OwnUs != 28_000 || calls[2].OwnUs != 19_000 {
		t.Errorf("own times %d and %d: each top call counts only the call of its own run", calls[0].OwnUs, calls[2].OwnUs)
	}
}

// ---- one tree

func TestChainByAnyRowOfTheTree(t *testing.T) {
	app, _ := newApp(t)
	mustPost(t, app, batchRows("car-1", "run-a", 1,
		chainCall(3, 2, 1, "c", "d", 3_000_000, 1000), chainCall(2, 1, 1, "b", "c", 4_000_000, 3000), chainCall(1, 0, 1, "a", "b", 6_000_000, 9000),
		chainCall(9, 0, 9, "x", "y", 7_000_000, 50000)))
	all, device := deviceTrees(t, app, "car-1"), deviceID(t, app, "car-1")
	for _, c := range all.Calls[1:] { // each row of the tree a > b > c > d gives the whole tree
		tree, found, err := app.store.Chain(device, c.ID)
		if err != nil || !found || shape(tree) != "a>b@0 b>c@1 c>d@2" {
			t.Errorf("by row %d (%s>%s): found %v, %s (%v)", c.ID, c.Client, c.Server, found, shape(tree), err)
		}
		if found && (tree[0].Share == nil || tree[0].OwnUs != 6000 || tree[2].OwnUs != 1000) {
			t.Errorf("by row %d: own times and shares are missing: %+v", c.ID, tree)
		}
	}
	tree, found, err := app.store.Chain(device, all.Calls[0].ID) // a call with nothing inside: a tree of one
	if err != nil || !found || shape(tree) != "x>y@0" {
		t.Errorf("the single call: found %v, %s (%v)", found, shape(tree), err)
	}
}

func TestChainUnknownRow(t *testing.T) {
	app, _ := newApp(t)
	mustPost(t, app, batchRows("car-1", "run-a", 1, chainCall(1, 0, 1, "a", "b", 6_000_000, 9000)))
	mustPost(t, app, batchRows("car-2", "run-a", 1, chainCall(1, 0, 1, "a", "b", 6_000_000, 9000)))
	device := deviceID(t, app, "car-1")
	two := deviceTrees(t, app, "car-2")
	if tree, found, _ := app.store.Chain(device, deviceTrees(t, app, "car-1").Calls[0].ID); !found || len(tree) != 1 { // its own row is found
		t.Errorf("the device's own row: found %v, %d rows", found, len(tree))
	}
	if tree, found, err := app.store.Chain(device, 987654); err != nil || found || len(tree) != 0 {
		t.Errorf("a row that is not there: found %v, %d rows (%v)", found, len(tree), err)
	}
	if _, found, _ := app.store.Chain(device, two.Calls[0].ID); found { // another device's row is not this device's
		t.Error("a row of another device was found")
	}
}

// ---- deadlocks

func TestOpenNowHasDeadlock(t *testing.T) {
	app, _ := newApp(t)
	mustPost(t, app, testdata(t, "deadlock.ndjson"))
	a := deviceTrees(t, app, "replay-t15b")
	if len(a.Open) != 3 {
		t.Fatalf("blocked calls: %d, want 3", len(a.Open))
	}
	got := ""
	for _, o := range a.Open {
		got += o.Client + ">" + o.Server + " "
		if o.Deadlock != 1 {
			t.Errorf("%s > %s: deadlock %d, want 1", o.Client, o.Server, o.Deadlock)
		}
	}
	if got != "demo_client>demo_relay demo_relay>demo_server demo_server>demo_relay " { // who waits on whom, in the order the calls began
		t.Errorf("order: %s", got)
	}
	if a.Open[0].Stid == nil || *a.Open[0].Stid != 1 || a.Open[2].Stid != nil || a.Open[2].Received {
		t.Errorf("server threads: %+v", a.Open)
	}

	// calls of a deadlock come before the others, however old those are
	app, _ = newApp(t)
	old := `{"k":"open","client":"old","ctid":1,"server":"slow","age_us":99000000,"received":true,"id":1,"parent":null,"root":1,"stid":2,"deadlock":0}`
	stuck := `{"k":"open","client":"p","ctid":1,"server":"q","age_us":2000000,"received":false,"id":7,"parent":null,"root":7,"stid":null,"deadlock":1}`
	mustPost(t, app, batchRows("car-1", "run-a", 1, old, stuck, openLine))
	a = deviceTrees(t, app, "car-1")
	if len(a.Open) != 3 || a.Open[0].Client != "p" || a.Open[1].Client != "old" || a.Open[2].Client != "demo_client" || a.Open[2].Deadlock != 0 {
		t.Errorf("got %+v", a.Open)
	}
}

func deadlockBatch(device string, seq int, blocked, deadlocked int) string {
	lines := []string{}
	for i := 1; i <= blocked; i++ {
		d := 0
		if i <= deadlocked {
			d = 1
		}
		lines = append(lines, fmt.Sprintf(`{"k":"open","client":"c%d","ctid":1,"server":"s","age_us":%d,"received":true,"id":%d,"parent":null,"root":%d,"stid":1,"deadlock":%d}`, i, 1000000*i, i, i, d))
	}
	return batchRows(device, "run-a", seq, lines...)
}

func TestDeviceRowCountsDeadlocked(t *testing.T) {
	app, _ := newApp(t)
	mustPost(t, app, testdata(t, "deadlock.ndjson"))
	var a devicesAnswer
	get(t, app, "/api/devices", &a)
	if d := byName(t, a.Devices, "replay-t15b"); d.Deadlocked != 3 || d.BlockedNow != 3 {
		t.Errorf("during the deadlock: deadlocked %d of %d blocked, want 3 of 3", d.Deadlocked, d.BlockedNow)
	}
	mustPost(t, app, testdata(t, "deadlock-over.ndjson")) // a later batch of the same run: the server was slain
	get(t, app, "/api/devices", &a)
	if d := byName(t, a.Devices, "replay-t15b"); d.Deadlocked != 0 || d.BlockedNow != 0 {
		t.Errorf("after the deadlock: deadlocked %d, blocked %d, want 0 and 0", d.Deadlocked, d.BlockedNow)
	}
	if got := shape(deviceTrees(t, app, "replay-t15b").Calls); !strings.Contains(got, "demo_client>demo_relay@0 demo_relay>demo_server@1 demo_server>demo_relay@2") {
		t.Errorf("its three calls ended as one tree: got %s", got)
	}
}

func TestDeadlockedDevicesComeFirst(t *testing.T) {
	app, _ := newApp(t)
	mustPost(t, app, deadlockBatch("car-a", 1, 5, 0)) // five blocked calls, no deadlock
	mustPost(t, app, deadlockBatch("car-b", 1, 2, 2)) // two blocked calls that block each other
	mustPost(t, app, deadlockBatch("car-c", 1, 0, 0))
	var a devicesAnswer
	get(t, app, "/api/devices", &a)
	if len(a.Devices) != 3 || a.Devices[0].Name != "car-b" || a.Devices[1].Name != "car-a" || a.Devices[2].Name != "car-c" {
		t.Errorf("order: %s %s %s, want car-b (a deadlock), car-a (more blocked calls), car-c", a.Devices[0].Name, a.Devices[1].Name, a.Devices[2].Name)
	}
	if a.Devices[0].Deadlocked != 2 || a.Devices[1].Deadlocked != 0 {
		t.Errorf("deadlocked: %d and %d, want 2 and 0", a.Devices[0].Deadlocked, a.Devices[1].Deadlocked)
	}
}

func TestOfflineDeviceShowsNoDeadlock(t *testing.T) {
	app, clock := newApp(t)
	mustPost(t, app, deadlockBatch("car-b", 1, 2, 2))
	clock.t = noon.Add(3 * time.Hour) // nothing came for hours: what it said in its last batch is old news
	var a devicesAnswer
	get(t, app, "/api/devices", &a)
	if d := byName(t, a.Devices, "car-b"); d.State != "offline" || d.Deadlocked != 0 || d.BlockedNow != 0 {
		t.Errorf("an offline device: %+v", d)
	}
	if open := deviceTrees(t, app, "car-b").Open; len(open) != 0 {
		t.Errorf("an offline device's blocked calls: %+v, want none", open)
	}
}

// ---- the API answers

func rawGet(t *testing.T, app *App, path string) string {
	t.Helper()
	rec := httptest.NewRecorder()
	app.routes().ServeHTTP(rec, httptest.NewRequest(http.MethodGet, path, nil))
	if rec.Code != 200 {
		t.Fatalf("GET %s: %d", path, rec.Code)
	}
	return rec.Body.String()
}

func TestDeviceAnswerHasTrees(t *testing.T) {
	app, _ := newApp(t)
	mustPost(t, app, testdata(t, "chain.ndjson"))
	mustPost(t, app, deadlockBatch("car-b", 1, 1, 1))
	body := rawGet(t, app, "/api/devices/replay-t15a")
	for _, key := range []string{`"id":`, `"depth":1`, `"guess":false`, `"own_us":`, `"share":0.`, `"share":null`} {
		if !strings.Contains(body, key) {
			t.Errorf("the answer has no %s", key)
		}
	}
	for _, key := range []string{`"run"`, `"callID"`, `"handed"`} { // what is only kept to build the tree stays inside
		if strings.Contains(body, key) {
			t.Errorf("the answer has %s", key)
		}
	}
	body = rawGet(t, app, "/api/devices/car-b")
	if !strings.Contains(body, `"stid":1,"deadlock":1`) || !strings.Contains(body, `"deadlocked":1`) {
		t.Errorf("a blocked call in a deadlock: %s", body)
	}
}

func TestDevicesAnswerHasDeadlocked(t *testing.T) {
	app, _ := newApp(t)
	mustPost(t, app, deadlockBatch("car-b", 1, 3, 2))
	mustPost(t, app, batch("car-c", "run-a", 1, 4))
	body := rawGet(t, app, "/api/devices")
	if !strings.Contains(body, `"deadlocked":2`) || !strings.Contains(body, `"deadlocked":0`) {
		t.Errorf("got %s", body)
	}
}
