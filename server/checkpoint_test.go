package main

import (
	"os"
	"path/filepath"
	"testing"
	"time"
)

// SQLite first writes to a log beside the data file, and moves the log into
// the file now and then: a checkpoint, with two syncs to disk. By default it
// does that inside the commit that fills the log. Seen in the load test: on a slow
// disk that commit then took up to 640 ms, with every other batch waiting
// behind it. So the server checkpoints by itself, between the batches.

func TestStoreDoesNotCheckpointInsideABatch(t *testing.T) {
	app, _ := newApp(t)
	for i := 0; i < 3; i++ { // every connection of the pool has the setting
		conn, err := app.store.db.Conn(t.Context())
		if err != nil {
			t.Fatal(err)
		}
		defer conn.Close()
		var pages int
		if err := conn.QueryRowContext(t.Context(), `PRAGMA wal_autocheckpoint`).Scan(&pages); err != nil || pages != 0 {
			t.Errorf("connection %d: wal_autocheckpoint is %d (%v), want 0: off", i, pages, err)
		}
	}
}

func TestStoreCheckpoint(t *testing.T) {
	path := filepath.Join(t.TempDir(), "test.db")
	app, _ := openApp(t, path)
	for seq := 1; seq <= 20; seq++ {
		post(t, app, batch("car-1", "run-a", seq, 9))
	}
	log, err := os.Stat(path + "-wal")
	if err != nil || log.Size() == 0 {
		t.Fatalf("the log after 20 batches: %v, %v: want it there and not empty", log, err)
	}

	// The usual checkpoint moves everything into the data file. It does not wait for anyone.
	if emptied, err := app.store.checkpoint(); err != nil || emptied {
		t.Fatalf("a checkpoint under the limit: emptied %v, %v: want it not to hold the batches back", emptied, err)
	}
	var busy, inLog, moved int64
	if err := app.store.db.QueryRow(`PRAGMA wal_checkpoint(PASSIVE)`).Scan(&busy, &inLog, &moved); err != nil || inLog == 0 || moved != inLog {
		t.Errorf("after a checkpoint: %d of %d pages of the log are in the data file (%v), want all", moved, inLog, err)
	}
	if n := count(t, app, `SELECT sum(n) FROM sums`); n != 180 {
		t.Errorf("calls stored: %d, want 180", n)
	}

	// Under steady load that never empties the log: a batch is always on its way. So when the
	// log has grown past its limit, the next checkpoint holds the batches back and empties it:
	// the next batch is written at the start of the log again.
	app.store.logLimitPages.Store(1)
	post(t, app, batch("car-1", "run-a", 21, 9))
	if emptied, err := app.store.checkpoint(); err != nil || !emptied {
		t.Fatalf("a checkpoint over the limit: emptied %v, %v: want the log emptied", emptied, err)
	}
	post(t, app, batch("car-1", "run-a", 22, 9))
	var after int64
	if err := app.store.db.QueryRow(`PRAGMA wal_checkpoint(PASSIVE)`).Scan(&busy, &after, &moved); err != nil || after <= 0 || after >= inLog {
		t.Errorf("the log after it was emptied and one batch came: %d pages (%v), want fewer than the %d of 20 batches", after, err, inLog)
	}
	if n := count(t, app, `SELECT sum(n) FROM sums`); n != 198 {
		t.Errorf("calls stored: %d, want 198", n)
	}
}

// Emptying the log has to wait until every reader has let go of it, and the batches wait
// with it. A read that takes long must not hold them up for long: the checkpoint gives up
// soon and tries again at its next turn.
func TestEmptyingTheLogDoesNotWaitLongForAReader(t *testing.T) {
	app, _ := newApp(t)
	for seq := 1; seq <= 5; seq++ {
		post(t, app, batch("car-1", "run-a", seq, 9))
	}
	rows, err := app.store.db.Query(`SELECT n FROM sums`) // a read that is not over: it holds on to its view of the log
	if err != nil || !rows.Next() {
		t.Fatalf("the read: %v", err)
	}
	defer rows.Close()

	app.store.logLimitPages.Store(1)
	start := time.Now()
	emptied, err := app.store.checkpoint()
	if held := time.Since(start); err != nil || emptied || held > time.Second {
		t.Errorf("with a reader in the way: emptied %v, %v, after %v: want it to give up within a second", emptied, err, held.Round(time.Millisecond))
	}
	if code, _ := post(t, app, batch("car-1", "run-a", 6, 9)); code != 200 { // batches go on
		t.Errorf("a batch after that: %d, want 200", code)
	}
	rows.Close()
	if emptied, err := app.store.checkpoint(); err != nil || !emptied {
		t.Errorf("with the reader gone: emptied %v, %v: want the log emptied", emptied, err)
	}
}

func TestStoreClosesTwice(t *testing.T) {
	app, _ := newApp(t)
	if err := app.store.Close(); err != nil {
		t.Fatal(err)
	}
	app.store.Close() // the test's own clean-up closes it once more: that must not hang or panic
}
