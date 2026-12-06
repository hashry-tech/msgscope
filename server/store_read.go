package main

import (
	"database/sql"
	"fmt"
	"sort"
	"strings"

	"msgscope/server/wire"
)

const (
	rateWindowMs  = 60 * 1000      // calls per second and the failed share: over the last minute
	worstWindowMs = 15 * 60 * 1000 // the worst call: of the last 15 minutes
)

// DeviceRow is one device as the fleet page shows it.
type DeviceRow struct {
	Name            string   `json:"name"`
	State           string   `json:"state"` // online, late or offline: worked out from last_seen_ms, never stored
	FirstSeenMs     int64    `json:"first_seen_ms"`
	LastSeenMs      int64    `json:"last_seen_ms"`
	Release         *string  `json:"release"`
	Machine         *string  `json:"machine"`
	CallsPerS       float64  `json:"calls_per_s"`  // over the last minute
	FailedShare     *float64 `json:"failed_share"` // of those calls; null when there were none
	WorstUs         *int64   `json:"worst_us"`     // the longest call of the last 15 minutes, and who made it
	WorstClient     *string  `json:"worst_client"`
	WorstServer     *string  `json:"worst_server"`
	WorstType       *string  `json:"worst_type"`
	BlockedNow      int64    `json:"blocked_now"` // calls blocked at the end of its newest batch
	OldestBlockedUs *int64   `json:"oldest_blocked_us"`
	Lost            int64    `json:"lost"`
	Partial         int64    `json:"partial"`
	DroppedBatches  int64    `json:"dropped_batches"`
	RunsActive      int64    `json:"runs_active"` // runs that sent in the last minute. 2 or more: two devices share this name.

	id int64
}

// deviceState: has the device sent lately?
func deviceState(nowMs, lastSeenMs int64, cfg Config) string {
	age := nowMs - lastSeenMs
	switch {
	case age < cfg.LateAfter.Milliseconds():
		return "online"
	case age < cfg.OfflineAfter.Milliseconds():
		return "late"
	}
	return "offline"
}

// each runs a query and calls row for every row of the answer.
func (s *Store) each(query string, args []any, row func(*sql.Rows) error) error {
	rows, err := s.db.Query(query, args...)
	if err != nil {
		return err
	}
	defer rows.Close()
	for rows.Next() {
		if err := row(rows); err != nil {
			return err
		}
	}
	return rows.Err()
}

// Devices gives every device, or only the one named. The worst comes first:
// those that still send before those that are offline, then by calls blocked
// now, then by the longest call, then by name.
func (s *Store) Devices(nowMs int64, cfg Config, only string) ([]DeviceRow, error) {
	where, args := "", []any{}
	if only != "" {
		where, args = " WHERE name = ?", []any{only}
	}
	out := []DeviceRow{}
	err := s.each(`SELECT id, name, first_seen, last_seen, release, machine, lost, partial, dropped_batches FROM devices`+where, args,
		func(r *sql.Rows) error {
			var d DeviceRow
			if err := r.Scan(&d.id, &d.Name, &d.FirstSeenMs, &d.LastSeenMs, &d.Release, &d.Machine, &d.Lost, &d.Partial, &d.DroppedBatches); err != nil {
				return err
			}
			d.State = deviceState(nowMs, d.LastSeenMs, cfg)
			out = append(out, d)
			return nil
		})
	if err != nil || len(out) == 0 {
		return out, err
	}

	// The rest is one fact per device from each of four queries. An offline
	// device gets none of them: what it said in its last batch is old news.
	sending := map[int64]*DeviceRow{}
	for i := range out {
		if out[i].State != "offline" {
			sending[out[i].id] = &out[i]
		}
	}
	// These read the totals each batch writes, not its summary rows: with 500 devices those are
	// a million rows in 15 minutes. For one device the queries say which rows they want, so that
	// SQLite goes straight to them: this runs for every batch stored, for the live event.
	which, batches := "1 = 1", "batches INDEXED BY batches_t"
	firstMinute := (nowMs - worstWindowMs) / minuteMs // the worst call counts whole minutes, as the fleet table does
	minutes := fmt.Sprintf("minute >= %d", firstMinute)
	if only != "" {
		which, batches = fmt.Sprintf("device_id = %d", out[0].id), "batches INDEXED BY batches_device_t"
		list := []string{}
		for m := firstMinute; m <= nowMs/minuteMs; m++ {
			list = append(list, fmt.Sprint(m))
		}
		minutes = "minute IN (" + strings.Join(list, ", ") + ")"
	}

	err = s.each(`SELECT device_id, sum(calls), sum(failed) FROM `+batches+` WHERE t > ? AND `+which+` GROUP BY device_id`, []any{nowMs - rateWindowMs},
		func(r *sql.Rows) error {
			var id, calls, bad int64
			if err := r.Scan(&id, &calls, &bad); err != nil {
				return err
			}
			if d := sending[id]; d != nil && calls > 0 {
				share := float64(bad) / float64(calls)
				d.CallsPerS, d.FailedShare = float64(calls)/(rateWindowMs/1000), &share
			}
			return nil
		})
	if err != nil {
		return nil, err
	}
	// SQLite fills the other columns from the row that holds the max(): whose call the worst was.
	err = s.each(`SELECT device_id, worst_client, worst_server, worst_type, max(worst_us) FROM device_minutes
		WHERE `+minutes+` AND `+which+` GROUP BY device_id`, nil,
		func(r *sql.Rows) error {
			var id, worst int64
			var client, server, typ string
			if err := r.Scan(&id, &client, &server, &typ, &worst); err != nil {
				return err
			}
			if d := sending[id]; d != nil {
				d.WorstUs, d.WorstClient, d.WorstServer, d.WorstType = &worst, &client, &server, &typ
			}
			return nil
		})
	if err != nil {
		return nil, err
	}
	err = s.each(`SELECT device_id, count(*), max(age_us) FROM open_now WHERE `+which+` GROUP BY device_id`, nil,
		func(r *sql.Rows) error {
			var id, blocked, oldest int64
			if err := r.Scan(&id, &blocked, &oldest); err != nil {
				return err
			}
			if d := sending[id]; d != nil {
				d.BlockedNow, d.OldestBlockedUs = blocked, &oldest
			}
			return nil
		})
	if err != nil {
		return nil, err
	}
	// Runs that sent in the last minute. Two of them are two devices only if the times they
	// sent in overlap: msgscope started again on one device is one run after the other.
	since := nowMs - rateWindowMs
	runs := "runs a INDEXED BY runs_last_seen"
	if only != "" {
		runs = "runs a INDEXED BY runs_device_last_seen"
	}
	err = s.each(`SELECT device_id, sum(EXISTS (
			SELECT 1 FROM runs b INDEXED BY runs_device_last_seen WHERE b.device_id = a.device_id AND b.last_seen > ?
				AND b.run <> a.run AND b.first_seen <= a.last_seen AND a.first_seen <= b.last_seen))
		FROM `+runs+` WHERE last_seen > ? AND `+which+` GROUP BY device_id`, []any{since, since},
		func(r *sql.Rows) error {
			var id, together int64
			if err := r.Scan(&id, &together); err != nil {
				return err
			}
			if d := sending[id]; d != nil {
				d.RunsActive = max(1, together)
			}
			return nil
		})
	if err != nil {
		return nil, err
	}

	worst := func(d *DeviceRow) int64 {
		if d.WorstUs == nil {
			return -1
		}
		return *d.WorstUs
	}
	sort.SliceStable(out, func(i, j int) bool {
		a, b := &out[i], &out[j]
		if (a.State == "offline") != (b.State == "offline") {
			return b.State == "offline"
		}
		if a.BlockedNow != b.BlockedNow {
			return a.BlockedNow > b.BlockedNow
		}
		if worst(a) != worst(b) {
			return worst(a) > worst(b)
		}
		return a.Name < b.Name
	})
	return out, nil
}

// HasDevice: has a device of this name ever sent?
func (s *Store) HasDevice(name string) (bool, error) {
	var n int
	err := s.db.QueryRow(`SELECT count(*) FROM devices WHERE name = ?`, name).Scan(&n)
	return n > 0, err
}

// PairRow is the calls of one client, server, type and result over a time span.
type PairRow struct {
	Client string `json:"client"`
	Server string `json:"server"`
	Type   string `json:"type"`
	Result string `json:"result"`
	N      int64  `json:"n"`
	AvgUs  int64  `json:"avg_us"`
	MaxUs  int64  `json:"max_us"`
}

// Pairs: one device's rows since sinceMs, added up. The slowest first.
func (s *Store) Pairs(device, sinceMs int64) ([]PairRow, error) {
	out := []PairRow{}
	err := s.each(`
		SELECT client, server, type, result, sum(n), sum(total_us), max(max_us) FROM sums
		WHERE device_id = ? AND t > ? GROUP BY client, server, type, result
		ORDER BY max(max_us) DESC, sum(n) DESC, client, server, type, result LIMIT 500`, []any{device, sinceMs},
		func(r *sql.Rows) error {
			var p PairRow
			var total int64
			if err := r.Scan(&p.Client, &p.Server, &p.Type, &p.Result, &p.N, &total, &p.MaxUs); err != nil {
				return err
			}
			if p.N > 0 {
				p.AvgUs = total / p.N
			}
			out = append(out, p)
			return nil
		})
	return out, err
}

// OpenRow is a call that was blocked at the end of the device's newest batch.
type OpenRow struct {
	Client   string `json:"client"`
	Ctid     int64  `json:"ctid"`
	Server   string `json:"server"`
	AgeUs    int64  `json:"age_us"`
	Received bool   `json:"received"`
}

// OpenNow: the calls a device said were blocked, the oldest first.
func (s *Store) OpenNow(device int64) ([]OpenRow, error) {
	out := []OpenRow{}
	err := s.each(`SELECT client, ctid, server, age_us, received FROM open_now WHERE device_id = ? ORDER BY age_us DESC, client, ctid`, []any{device},
		func(r *sql.Rows) error {
			var o OpenRow
			if err := r.Scan(&o.Client, &o.Ctid, &o.Server, &o.AgeUs, &o.Received); err != nil {
				return err
			}
			out = append(out, o)
			return nil
		})
	return out, err
}

// CallRow is one call in full, with the columns of the terminal's lines view.
// A pointer is nil where the device did not know.
type CallRow struct {
	TMs       int64  `json:"t_ms"` // when it ended, on the server's clock
	Client    string `json:"client"`
	Ctid      *int64 `json:"ctid"`
	Server    string `json:"server"`
	Stid      *int64 `json:"stid"`
	Type      string `json:"type"`
	Result    string `json:"result"`
	WaitUs    *int64 `json:"wait_us"`
	ServiceUs *int64 `json:"service_us"`
	TotalUs   int64  `json:"total_us"`
}

// callRow turns a call of a batch into the row that is stored and shown. The
// call ended some time before the end of its batch, on the device's clock.
// The batch ended about when it arrived, on ours.
func callRow(h *wire.Hello, c *wire.Call, arrivedMs int64) CallRow {
	ago := (h.ToUs - c.EndUs) / 1000
	if ago < 0 || ago > 24*3600*1000 {
		ago = 0
	}
	return CallRow{TMs: arrivedMs - ago, Client: sideName(c.Client), Ctid: c.Client.Tid, Server: sideName(c.Server), Stid: c.Server.Tid,
		Type: c.ShowType, Result: c.ShowResult, WaitUs: c.WaitUs, ServiceUs: c.ServiceUs, TotalUs: c.TotalUs}
}

// Calls: the newest calls a device sent in full, the newest first.
func (s *Store) Calls(device int64, limit int) ([]CallRow, error) {
	out := []CallRow{}
	err := s.each(`
		SELECT t, client, ctid, server, stid, type, result, wait_us, service_us, total_us FROM calls
		WHERE device_id = ? ORDER BY t DESC, rowid DESC LIMIT ?`, []any{device, limit},
		func(r *sql.Rows) error {
			var c CallRow
			if err := r.Scan(&c.TMs, &c.Client, &c.Ctid, &c.Server, &c.Stid, &c.Type, &c.Result, &c.WaitUs, &c.ServiceUs, &c.TotalUs); err != nil {
				return err
			}
			out = append(out, c)
			return nil
		})
	return out, err
}

// FleetPair is one client, server and type across all devices.
type FleetPair struct {
	Client  string `json:"client"`
	Server  string `json:"server"`
	Type    string `json:"type"`
	Devices int64  `json:"devices"` // on how many devices it was seen
	N       int64  `json:"n"`
	Failed  int64  `json:"failed"`
	AvgUs   int64  `json:"avg_us"`
	MaxUs   int64  `json:"max_us"`
}

// FleetPairs: the calls of all devices, added up per client, server and type.
// The slowest first. It counts whole minutes: from the start of the minute
// that sinceMs is in. It reads the totals that each batch writes
// (fleet_minutes and pair_devices), not the summary rows.
func (s *Store) FleetPairs(sinceMs int64) ([]FleetPair, error) {
	from := sinceMs / minuteMs
	type pair struct{ client, server, typ string }
	devices := map[pair]int64{}
	err := s.each(`SELECT client, server, type, count(*) FROM pair_devices WHERE last_t >= ? GROUP BY client, server, type`, []any{from * minuteMs},
		func(r *sql.Rows) error {
			var p pair
			var n int64
			if err := r.Scan(&p.client, &p.server, &p.typ, &n); err != nil {
				return err
			}
			devices[p] = n
			return nil
		})
	if err != nil {
		return nil, err
	}
	out := []FleetPair{}
	err = s.each(`
		SELECT client, server, type, sum(n), sum(failed), sum(total_us), max(max_us)
		FROM fleet_minutes WHERE minute >= ? GROUP BY client, server, type
		ORDER BY max(max_us) DESC, sum(n) DESC, client, server, type LIMIT 200`, []any{from},
		func(r *sql.Rows) error {
			var p FleetPair
			var total int64
			if err := r.Scan(&p.Client, &p.Server, &p.Type, &p.N, &p.Failed, &total, &p.MaxUs); err != nil {
				return err
			}
			if p.N > 0 {
				p.AvgUs = total / p.N
			}
			p.Devices = devices[pair{p.Client, p.Server, p.Type}]
			out = append(out, p)
			return nil
		})
	return out, err
}
