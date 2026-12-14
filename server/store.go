package main

import (
	"context"
	"database/sql"
	"errors"
	"fmt"
	"log"
	"net/url"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"msgscope/server/wire"

	_ "modernc.org/sqlite" // the SQLite driver, in plain Go: no C compiler is needed to build the server
)

// Every time is the server's clock in milliseconds since 1970. A device's own
// clock is never stored: it is only used to place a call inside its batch.
const schema = `
CREATE TABLE IF NOT EXISTS devices (
	id              INTEGER PRIMARY KEY,
	name            TEXT NOT NULL UNIQUE,   -- the name the device reports
	first_seen      INTEGER NOT NULL,
	last_seen       INTEGER NOT NULL,
	release         TEXT,
	machine         TEXT,
	lost            INTEGER NOT NULL DEFAULT 0,   -- the newest counts the device reported
	partial         INTEGER NOT NULL DEFAULT 0,
	dropped_batches INTEGER NOT NULL DEFAULT 0
);

-- One start of msgscope on a device. last_seq is the newest batch number stored for it:
-- a batch that is not above it is a repeat. Kept per run, not per device: two devices may
-- share a name.
-- first_seen and last_seen say when the run sent. Two runs under one name whose times overlap
-- are two devices. One run after the other is msgscope started again.
CREATE TABLE IF NOT EXISTS runs (
	device_id  INTEGER NOT NULL,
	run        TEXT NOT NULL,
	last_seq   INTEGER NOT NULL,
	last_seen  INTEGER NOT NULL,
	first_seen INTEGER NOT NULL DEFAULT 0,
	PRIMARY KEY (device_id, run)
);
-- For "which runs sent in the last minute", over all devices and for one. Without them the
-- device list read every run ever seen, and a device that replays a trace makes a new run each time.
CREATE INDEX IF NOT EXISTS runs_last_seen ON runs (last_seen);
CREATE INDEX IF NOT EXISTS runs_device_last_seen ON runs (device_id, last_seen);

-- The calls of one client, server, type and result in one batch, added up.
CREATE TABLE IF NOT EXISTS sums (
	device_id INTEGER NOT NULL,
	t         INTEGER NOT NULL,   -- when the batch arrived
	client    TEXT NOT NULL,
	server    TEXT NOT NULL,
	type      TEXT NOT NULL,      -- as the lines view shows it: write, open, 0x200
	result    TEXT NOT NULL,      -- ok, ETIMEDOUT, reply, ...
	n         INTEGER NOT NULL,
	total_us  INTEGER NOT NULL,
	max_us    INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS sums_device_t ON sums (device_id, t);
CREATE INDEX IF NOT EXISTS sums_t ON sums (t);

-- A call sent in full: slow, or no reply, or made inside such a call. NULL where the device did not know.
-- The last six columns tie calls into trees. A call's id counts inside one run of msgscope, so
-- a tree is the rows with the same device, run and root_id. An older msgscope sends none of
-- them, and its rows keep NULL there. A data file made before them gets the columns, and the
-- two indexes for them, in addChainColumns().
CREATE TABLE IF NOT EXISTS calls (
	device_id  INTEGER NOT NULL,
	t          INTEGER NOT NULL,  -- when the call ended
	client     TEXT NOT NULL,
	ctid       INTEGER,
	server     TEXT NOT NULL,
	stid       INTEGER,
	type       TEXT NOT NULL,
	result     TEXT NOT NULL,
	wait_us    INTEGER,
	service_us INTEGER,
	total_us   INTEGER NOT NULL,
	run        TEXT,              -- the run the ids belong to
	call_id    INTEGER,           -- the call's id in its run
	parent_id  INTEGER,           -- the call it was made inside; NULL for a top call
	root_id    INTEGER,           -- the top call of its tree
	guess      INTEGER,           -- 1: the link to its parent is a guess
	handed     INTEGER            -- 1: another thread answered than the one that received
);
CREATE INDEX IF NOT EXISTS calls_device_t ON calls (device_id, t);
CREATE INDEX IF NOT EXISTS calls_t ON calls (t);

-- The calls that were blocked at the end of a device's newest batch. Replaced with every batch.
CREATE TABLE IF NOT EXISTS open_now (
	device_id INTEGER NOT NULL,
	client    TEXT NOT NULL,
	ctid      INTEGER NOT NULL,
	server    TEXT NOT NULL,
	age_us    INTEGER NOT NULL,
	received  INTEGER NOT NULL,
	stid      INTEGER,            -- the server thread that has the message
	call_id   INTEGER,
	parent_id INTEGER,
	deadlock  INTEGER             -- the number of the deadlock the call is in; 0 or NULL for none
);
CREATE INDEX IF NOT EXISTS open_now_device ON open_now (device_id);

-- The four tables below are totals, written with each batch. The device list
-- and the fleet table read them. Adding up the summary rows on every request
-- took seconds with 500 devices.

-- One row per stored batch: for a device's calls per second and failed share.
-- The first index holds all four columns, so the device list reads only the index.
CREATE TABLE IF NOT EXISTS batches (
	device_id INTEGER NOT NULL,
	t         INTEGER NOT NULL,      -- when the batch arrived
	calls     INTEGER NOT NULL,
	failed    INTEGER NOT NULL       -- how many of them failed, by the rule of isFailed()
);
CREATE INDEX IF NOT EXISTS batches_t ON batches (t, device_id, calls, failed);
CREATE INDEX IF NOT EXISTS batches_device_t ON batches (device_id, t);

-- A device's longest call in each minute of arrival, and whose it was: for its worst call of the last 15 minutes.
CREATE TABLE IF NOT EXISTS device_minutes (
	minute       INTEGER NOT NULL,   -- the arrival time in whole minutes
	device_id    INTEGER NOT NULL,
	worst_us     INTEGER NOT NULL,
	worst_client TEXT NOT NULL,
	worst_server TEXT NOT NULL,
	worst_type   TEXT NOT NULL,
	PRIMARY KEY (minute, device_id)
) WITHOUT ROWID;

-- All devices added up, per minute of arrival and per client, server and type.
CREATE TABLE IF NOT EXISTS fleet_minutes (
	minute   INTEGER NOT NULL,       -- the arrival time in whole minutes
	client   TEXT NOT NULL,
	server   TEXT NOT NULL,
	type     TEXT NOT NULL,
	n        INTEGER NOT NULL,
	failed   INTEGER NOT NULL,
	total_us INTEGER NOT NULL,
	max_us   INTEGER NOT NULL,
	PRIMARY KEY (minute, client, server, type)
) WITHOUT ROWID;

-- When a device last sent a row of a client, server and type. From it: on how many devices a pair was seen.
-- The device comes first in the key, so the rows one batch touches lie next to each other. With the
-- client first they were spread over the whole table, and storing a batch took 40 ms instead of 10.
CREATE TABLE IF NOT EXISTS pair_devices (
	device_id INTEGER NOT NULL,
	client    TEXT NOT NULL,
	server    TEXT NOT NULL,
	type      TEXT NOT NULL,
	last_t    INTEGER NOT NULL,
	PRIMARY KEY (device_id, client, server, type)
) WITHOUT ROWID;
`

const minuteMs = 60 * 1000

// What does not count as a failed call. The result is the word the lines view
// prints: "ok", "reply" and "status" are not failures; an error name is, and
// so is "unblocked" (no reply). "-" is the row for calls beyond the row limit.
// ENOENT is not counted either: a path search on QNX gets that answer all the
// time, and with it a healthy device showed 9 to 17% failed calls.
var notFailed = []string{"ok", "reply", "status", "-", "ENOENT"}

func isFailed(result string) bool { return !slices.Contains(notFailed, result) }

// The same rule for SQL. Only filling the totals of an old data file needs it.
var failedCall = `result NOT IN ('` + strings.Join(notFailed, `', '`) + `')`

// Store keeps what the devices send, in one SQLite file.
type Store struct {
	db    *sql.DB
	write sync.Mutex // SQLite takes one writer at a time: writes queue up here, not inside the driver

	file          *os.File     // the data file once more, only to sync it: see checkpoint()
	logLimitPages atomic.Int64 // a log longer than this is emptied by the next checkpoint
	stop          chan struct{}
	stopped       chan struct{}
	closing       sync.Once
	closeErr      error
}

// With 500 devices the log grows by 6 MB a second: every commit writes each
// page it touched in full. A checkpoint every 2 seconds keeps each one small.
// The limit is reached about every 45 seconds, and then the batches are held
// back while the log is emptied: see checkpoint().
const (
	checkpointEvery = 2 * time.Second
	logLimitPages   = 256 << 20 / 4096 // 256 MB of SQLite's 4 KB pages
)

// OpenStore opens the file, makes it if it is not there, and makes the tables
// that are missing. WAL mode lets the page read while a batch is written.
func OpenStore(path string) (*Store, error) {
	q := url.Values{}
	q.Add("_pragma", "journal_mode(WAL)")
	q.Add("_pragma", "busy_timeout(5000)")
	q.Add("_pragma", "synchronous(NORMAL)")
	q.Add("_pragma", "wal_autocheckpoint(0)") // the store checkpoints by itself: see checkpoint()
	// SQLite reads the name as a URI: a %, a ? or a # in a file name must be written as %25, %3f, %23.
	name := strings.NewReplacer("%", "%25", "?", "%3f", "#", "%23").Replace(filepath.ToSlash(path))
	dsn := (&url.URL{Scheme: "file", Opaque: name, RawQuery: q.Encode()}).String()

	db, err := sql.Open("sqlite", dsn)
	if err != nil {
		return nil, err
	}
	if _, err := db.Exec(schema); err != nil {
		db.Close()
		return nil, fmt.Errorf("cannot open the data file %s: %w", path, err)
	}
	if err := addRunsFirstSeen(db); err != nil {
		db.Close()
		return nil, fmt.Errorf("cannot bring the data file %s up to date: %w", path, err)
	}
	if err := addChainColumns(db); err != nil {
		db.Close()
		return nil, fmt.Errorf("cannot bring the data file %s up to date: %w", path, err)
	}
	if err := fillTotals(db); err != nil {
		db.Close()
		return nil, fmt.Errorf("cannot bring the data file %s up to date: %w", path, err)
	}
	file, err := os.OpenFile(path, os.O_RDWR, 0)
	if err != nil {
		db.Close()
		return nil, fmt.Errorf("cannot open the data file %s: %w", path, err)
	}
	s := &Store{db: db, file: file, stop: make(chan struct{}), stopped: make(chan struct{})}
	s.logLimitPages.Store(logLimitPages)
	go s.checkpoints()
	return s, nil
}

// checkpoints runs a checkpoint every few seconds until the store is closed.
func (s *Store) checkpoints() {
	defer close(s.stopped)
	tick := time.NewTicker(checkpointEvery)
	defer tick.Stop()
	for {
		select {
		case <-s.stop:
			return
		case <-tick.C:
			if _, err := s.checkpoint(); err != nil {
				log.Printf("checkpoint: %v", err)
			}
		}
	}
}

// checkpoint moves what SQLite's log holds into the data file. SQLite would do
// that by itself, inside the commit that fills the log, with two syncs to
// disk: on a slow disk that commit took up to 640 ms, and every other batch
// waited behind it. Done here it holds nobody up: batches go on being written
// to the log meanwhile.
//
// That way the log only starts from its beginning again when no batch came in
// during a checkpoint. Under steady load one always does, and the log would
// grow for ever. So when it is over its limit, the batches are held back for
// one short checkpoint, after which the next batch is written at the start of
// the log. It reports true when it did that.
func (s *Store) checkpoint() (emptied bool, err error) {
	// One round: move what can be moved, then sync the data file. SQLite itself only syncs
	// it when the whole log was moved, and under steady load it never is. The pages would
	// then pile up unsynced until the log is emptied, with the batches waiting.
	var busy, pages, moved int64
	round := func() error {
		if err := s.db.QueryRow(`PRAGMA wal_checkpoint(PASSIVE)`).Scan(&busy, &pages, &moved); err != nil {
			return err
		}
		return s.file.Sync()
	}
	if err := round(); err != nil {
		return false, err
	}
	if pages <= s.logLimitPages.Load() {
		return false, nil
	}
	// Over the limit. A round leaves behind what was written while it ran, so one more goes
	// first: it is short, and leaves little for the one that holds the batches back.
	if err := round(); err != nil {
		return false, err
	}
	// The last step has to wait until every reader has let go of the log, and the batches wait
	// with it. So it waits a quarter of a second at most, not the 5 seconds every other
	// statement gets: a long read (a day of one device's rows) would hold every batch that
	// long. If a reader is in the way, the next turn tries again. The setting belongs to
	// the connection, so this one is taken out of the pool and put back as it was.
	ctx := context.Background()
	conn, err := s.db.Conn(ctx)
	if err != nil {
		return false, err
	}
	defer conn.Close()
	if _, err := conn.ExecContext(ctx, `PRAGMA busy_timeout = 250`); err != nil {
		return false, err
	}
	defer conn.ExecContext(ctx, `PRAGMA busy_timeout = 5000`)

	s.write.Lock()
	defer s.write.Unlock()
	start := time.Now()
	// RESTART, not TRUNCATE: the log file keeps its size and the next batch is written at
	// its start. TRUNCATE would cut the file to nothing each time, only for it to grow again.
	err = conn.QueryRowContext(ctx, `PRAGMA wal_checkpoint(RESTART)`).Scan(&busy, &pages, &moved)
	if held := time.Since(start); err == nil && busy == 0 && held > time.Second {
		log.Printf("emptying the log held the batches back for %.1f s: the disk is slow to sync", held.Seconds())
	}
	return err == nil && busy == 0, err
}

// A data file made before the totals has summary rows and no totals. They are
// made from the summary rows, once. All rows of one batch have the same
// device and arrival time, so that pair stands for the batch.
func fillTotals(db *sql.DB) error {
	var totals, rows int
	if err := db.QueryRow(`SELECT EXISTS (SELECT 1 FROM batches), EXISTS (SELECT 1 FROM sums)`).Scan(&totals, &rows); err != nil {
		return err
	}
	if totals == 1 || rows == 0 {
		return nil
	}
	tx, err := db.Begin()
	if err != nil {
		return err
	}
	defer tx.Rollback()
	failed := `sum(CASE WHEN ` + failedCall + ` THEN n ELSE 0 END)`
	for _, q := range []string{
		`INSERT INTO batches (device_id, t, calls, failed) SELECT device_id, t, sum(n), ` + failed + ` FROM sums GROUP BY device_id, t`,
		// SQLite fills client, server and type from the row that holds the max()
		`INSERT INTO device_minutes (minute, device_id, worst_us, worst_client, worst_server, worst_type)
			SELECT t / ` + fmt.Sprint(minuteMs) + `, device_id, max(max_us), client, server, type FROM sums GROUP BY 1, 2`,
		`INSERT INTO fleet_minutes (minute, client, server, type, n, failed, total_us, max_us)
			SELECT t / ` + fmt.Sprint(minuteMs) + `, client, server, type, sum(n), ` + failed + `, sum(total_us), max(max_us) FROM sums GROUP BY 1, 2, 3, 4`,
		`INSERT INTO pair_devices (device_id, client, server, type, last_t)
			SELECT device_id, client, server, type, max(t) FROM sums GROUP BY 1, 2, 3, 4`,
	} {
		if _, err := tx.Exec(q); err != nil {
			return err
		}
	}
	return tx.Commit()
}

// A data file made before runs had first_seen gets the column. What is known
// of such a run is when it last sent, so that is taken as its start.
func addRunsFirstSeen(db *sql.DB) error {
	var has int
	if err := db.QueryRow(`SELECT count(*) FROM pragma_table_info('runs') WHERE name = 'first_seen'`).Scan(&has); err != nil {
		return err
	}
	if has > 0 {
		return nil
	}
	if _, err := db.Exec(`ALTER TABLE runs ADD COLUMN first_seen INTEGER NOT NULL DEFAULT 0`); err != nil {
		return err
	}
	_, err := db.Exec(`UPDATE runs SET first_seen = last_seen`)
	return err
}

// A data file made before call chains gets their columns: six in calls, four
// in open_now. They are only added, each allowed to be empty, so the rows that
// are there stay as they are and show as single calls. An older server opens
// the file afterwards and ignores them. The two indexes are for reading trees:
// "is this call's top call stored?" and "the rows of this tree".
func addChainColumns(db *sql.DB) error {
	for _, c := range []struct{ table, column, kind string }{
		{"calls", "run", "TEXT"}, {"calls", "call_id", "INTEGER"}, {"calls", "parent_id", "INTEGER"},
		{"calls", "root_id", "INTEGER"}, {"calls", "guess", "INTEGER"}, {"calls", "handed", "INTEGER"},
		{"open_now", "stid", "INTEGER"}, {"open_now", "call_id", "INTEGER"}, {"open_now", "parent_id", "INTEGER"},
		{"open_now", "deadlock", "INTEGER"},
	} {
		var has int
		if err := db.QueryRow(`SELECT count(*) FROM pragma_table_info(?) WHERE name = ?`, c.table, c.column).Scan(&has); err != nil {
			return err
		}
		if has > 0 {
			continue
		}
		if _, err := db.Exec(`ALTER TABLE ` + c.table + ` ADD COLUMN ` + c.column + ` ` + c.kind); err != nil {
			return err
		}
	}
	for _, q := range []string{
		`CREATE INDEX IF NOT EXISTS calls_run_id ON calls (device_id, run, call_id)`,
		`CREATE INDEX IF NOT EXISTS calls_run_root ON calls (device_id, run, root_id)`,
	} {
		if _, err := db.Exec(q); err != nil {
			return err
		}
	}
	return nil
}

// Close stops the checkpoints and closes the file. SQLite empties the log into
// the data file as the last connection closes. A second Close does nothing.
func (s *Store) Close() error {
	s.closing.Do(func() {
		close(s.stop)
		<-s.stopped
		s.closeErr = s.db.Close()
		s.file.Close() // after the database: on Linux, closing any handle of a file drops the locks SQLite holds on it
	})
	return s.closeErr
}

func nullIfEmpty(s string) any {
	if s == "" {
		return nil
	}
	return s
}

// The name of a call's side, as the terminal shows it.
func sideName(s wire.Side) string {
	if s.Name != nil && *s.Name != "" {
		return *s.Name
	}
	return fmt.Sprintf("pid %d", s.Pid)
}

// keepCall: does this call of a batch go into the history? In a normal batch
// the device has chosen: it sends only slow calls and calls with no reply.
// A tail batch holds every call, so the same choice is made here, with the
// device's own limit. Else a minute of tail would bury the slow calls.
func keepCall(h *wire.Hello, c *wire.Call) bool {
	if !h.Tail || h.SlowUs <= 0 {
		return true
	}
	return c.Result == "unblocked" || c.TotalUs >= h.SlowUs
}

// Ingest stores one batch, once. nowMs is when it arrived. It reports true,
// and stores nothing but "the device is alive", when the batch is a repeat:
// one whose number is not above the last one stored for its run.
func (s *Store) Ingest(b *wire.Batch, nowMs int64) (repeat bool, err error) {
	s.write.Lock()
	defer s.write.Unlock()

	tx, err := s.db.Begin()
	if err != nil {
		return false, err
	}
	defer tx.Rollback() // does nothing after a commit

	h := &b.Hello
	if _, err = tx.Exec(`
		INSERT INTO devices (name, first_seen, last_seen, release, machine, lost, partial, dropped_batches)
		VALUES (?, ?, ?, ?, ?, ?, ?, ?)
		ON CONFLICT (name) DO UPDATE SET last_seen = excluded.last_seen, release = excluded.release, machine = excluded.machine,
			lost = excluded.lost, partial = excluded.partial, dropped_batches = excluded.dropped_batches`,
		h.Device, nowMs, nowMs, nullIfEmpty(h.Release), nullIfEmpty(h.Machine), h.Lost, h.Partial, h.DroppedBatches); err != nil {
		return false, err
	}
	var device int64
	if err = tx.QueryRow(`SELECT id FROM devices WHERE name = ?`, h.Device).Scan(&device); err != nil {
		return false, err
	}

	var last int64
	err = tx.QueryRow(`SELECT last_seq FROM runs WHERE device_id = ? AND run = ?`, device, h.Run).Scan(&last)
	if err != nil && !errors.Is(err, sql.ErrNoRows) {
		return false, err
	}
	if err == nil && h.Seq <= last {
		if _, err = tx.Exec(`UPDATE runs SET last_seen = ? WHERE device_id = ? AND run = ?`, nowMs, device, h.Run); err != nil {
			return false, err
		}
		return true, tx.Commit()
	}
	if _, err = tx.Exec(`
		INSERT INTO runs (device_id, run, last_seq, last_seen, first_seen) VALUES (?, ?, ?, ?, ?)
		ON CONFLICT (device_id, run) DO UPDATE SET last_seq = excluded.last_seq, last_seen = excluded.last_seen`,
		device, h.Run, h.Seq, nowMs, nowMs); err != nil {
		return false, err
	}

	if err = storeSums(tx, device, nowMs, b.Sums); err != nil {
		return false, err
	}
	for i := range b.Calls {
		if !keepCall(h, &b.Calls[i]) {
			continue
		}
		c := callRow(h, &b.Calls[i], nowMs) // the same row the live stream sends
		// Where the call stands in its chain, as the device said. An id means something only
		// inside its run, so the run is stored with it. An older msgscope sends none of this.
		w := &b.Calls[i]
		var run any
		if w.ID != nil {
			run = h.Run
		}
		if _, err = tx.Exec(`
			INSERT INTO calls (device_id, t, client, ctid, server, stid, type, result, wait_us, service_us, total_us,
				run, call_id, parent_id, root_id, guess, handed)
			VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
			device, c.TMs, c.Client, c.Ctid, c.Server, c.Stid, c.Type, c.Result, c.WaitUs, c.ServiceUs, c.TotalUs,
			run, w.ID, w.Parent, w.Root, w.Guess, w.Handed); err != nil {
			return false, err
		}
	}
	if _, err = tx.Exec(`DELETE FROM open_now WHERE device_id = ?`, device); err != nil {
		return false, err
	}
	for _, o := range b.Opens {
		if _, err = tx.Exec(`INSERT INTO open_now (device_id, client, ctid, server, age_us, received, stid, call_id, parent_id, deadlock)
			VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
			device, o.Client, o.Ctid, o.Server, o.AgeUs, o.Received, o.Stid, o.ID, o.Parent, o.Deadlock); err != nil {
			return false, err
		}
	}
	return false, tx.Commit()
}

// insertRows runs an INSERT for many rows at once: `head VALUES (?, ?), (?, ?), ... tail`.
// args holds the rows one after the other, each `width` values wide. One
// statement per row cost more in the going back and forth than in the storing:
// a batch of 80 rows took 10 ms, and four fifths of that was waiting.
func insertRows(tx *sql.Tx, head, tail string, width int, args []any) error {
	const most = 100 // rows per statement: SQLite takes 32,766 values in one
	one := "(?" + strings.Repeat(", ?", width-1) + ")"
	for len(args) > 0 {
		n := min(len(args)/width, most)
		if _, err := tx.Exec(head+" VALUES "+one+strings.Repeat(", "+one, n-1)+" "+tail, args[:n*width]...); err != nil {
			return err
		}
		args = args[n*width:]
	}
	return nil
}

// storeSums writes a batch's summary rows, and its totals: one batches row,
// the device's worst call of this minute, and per client, server and type a
// fleet_minutes row added to and a pair_devices row moved on. A batch with no
// rows still gets its batches row.
func storeSums(tx *sql.Tx, device, nowMs int64, sums []wire.Sum) error {
	type pair struct{ client, server, typ string }
	type total struct{ n, failed, totalUs, maxUs int64 }
	pairs := map[pair]*total{}
	var calls, failed int64
	var worst *wire.Sum

	rows := make([]any, 0, len(sums)*9)
	for i := range sums {
		r := &sums[i]
		rows = append(rows, device, nowMs, r.Client, r.Server, r.Type, r.Result, r.N, r.TotalUs, r.MaxUs)
		bad := int64(0)
		if isFailed(r.Result) {
			bad = r.N
		}
		calls, failed = calls+r.N, failed+bad
		if worst == nil || r.MaxUs > worst.MaxUs {
			worst = r
		}
		p := pairs[pair{r.Client, r.Server, r.Type}]
		if p == nil {
			p = &total{}
			pairs[pair{r.Client, r.Server, r.Type}] = p
		}
		p.n, p.failed, p.totalUs, p.maxUs = p.n+r.N, p.failed+bad, p.totalUs+r.TotalUs, max(p.maxUs, r.MaxUs)
	}
	if err := insertRows(tx, `INSERT INTO sums (device_id, t, client, server, type, result, n, total_us, max_us)`, ``, 9, rows); err != nil {
		return err
	}
	if _, err := tx.Exec(`INSERT INTO batches (device_id, t, calls, failed) VALUES (?, ?, ?, ?)`, device, nowMs, calls, failed); err != nil {
		return err
	}
	if worst == nil {
		return nil
	}
	if _, err := tx.Exec(`
		INSERT INTO device_minutes (minute, device_id, worst_us, worst_client, worst_server, worst_type) VALUES (?, ?, ?, ?, ?, ?)
		ON CONFLICT (minute, device_id) DO UPDATE SET worst_us = excluded.worst_us, worst_client = excluded.worst_client,
			worst_server = excluded.worst_server, worst_type = excluded.worst_type WHERE excluded.worst_us > worst_us`,
		nowMs/minuteMs, device, worst.MaxUs, worst.Client, worst.Server, worst.Type); err != nil {
		return err
	}

	minutes, seen := make([]any, 0, len(pairs)*8), make([]any, 0, len(pairs)*5)
	for k, p := range pairs {
		minutes = append(minutes, nowMs/minuteMs, k.client, k.server, k.typ, p.n, p.failed, p.totalUs, p.maxUs)
		seen = append(seen, device, k.client, k.server, k.typ, nowMs)
	}
	if err := insertRows(tx, `INSERT INTO fleet_minutes (minute, client, server, type, n, failed, total_us, max_us)`,
		`ON CONFLICT (minute, client, server, type) DO UPDATE SET n = n + excluded.n, failed = failed + excluded.failed,
			total_us = total_us + excluded.total_us, max_us = max(max_us, excluded.max_us)`, 8, minutes); err != nil {
		return err
	}
	return insertRows(tx, `INSERT INTO pair_devices (device_id, client, server, type, last_t)`,
		`ON CONFLICT (device_id, client, server, type) DO UPDATE SET last_t = max(last_t, excluded.last_t)`, 5, seen)
}

// Deleted says how many rows a clean-up removed.
type Deleted struct{ Sums, Calls, Devices int64 }

// DeleteOld removes summary rows, their totals and calls from before the given
// times, and then every device that has no row left and was last heard from
// before devicesBefore. Such a device's runs go with it: if it ever sends
// again, it is a new device.
func (s *Store) DeleteOld(sumsBefore, callsBefore, devicesBefore int64) (Deleted, error) {
	s.write.Lock()
	defer s.write.Unlock()

	var d Deleted
	tx, err := s.db.Begin()
	if err != nil {
		return d, err
	}
	defer tx.Rollback()

	// Summary rows and their totals go by whole minutes: fleet_minutes and device_minutes
	// hold a minute as one row. Cut by the second, a minute's totals outlived some of the
	// rows they were made from, and a device deleted with its last rows left a pair in the
	// fleet table "on 0 devices".
	sumsBefore = sumsBefore / minuteMs * minuteMs
	res, err := tx.Exec(`DELETE FROM sums WHERE t < ?`, sumsBefore)
	if err != nil {
		return d, err
	}
	d.Sums, _ = res.RowsAffected()
	if res, err = tx.Exec(`DELETE FROM calls WHERE t < ?`, callsBefore); err != nil {
		return d, err
	}
	d.Calls, _ = res.RowsAffected()
	// The totals go with the summary rows they were made from. A minute is kept or deleted whole.
	for query, before := range map[string]int64{
		`DELETE FROM batches WHERE t < ?`:             sumsBefore,
		`DELETE FROM pair_devices WHERE last_t < ?`:   sumsBefore,
		`DELETE FROM fleet_minutes WHERE minute < ?`:  sumsBefore / minuteMs,
		`DELETE FROM device_minutes WHERE minute < ?`: sumsBefore / minuteMs,
	} {
		if _, err = tx.Exec(query, before); err != nil {
			return d, err
		}
	}

	const dead = `SELECT id FROM devices WHERE last_seen < ?
		AND NOT EXISTS (SELECT 1 FROM sums WHERE sums.device_id = devices.id)
		AND NOT EXISTS (SELECT 1 FROM calls WHERE calls.device_id = devices.id)`
	for _, table := range []string{"runs", "open_now", "batches", "device_minutes", "pair_devices"} {
		if _, err = tx.Exec(`DELETE FROM `+table+` WHERE device_id IN (`+dead+`)`, devicesBefore); err != nil {
			return d, err
		}
	}
	if res, err = tx.Exec(`DELETE FROM devices WHERE id IN (`+dead+`)`, devicesBefore); err != nil {
		return d, err
	}
	d.Devices, _ = res.RowsAffected()
	return d, tx.Commit()
}
