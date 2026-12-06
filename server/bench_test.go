package main

import (
	"fmt"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"msgscope/server/wire"
)

// How long do the two lists take with 500 devices that have sent every 10
// seconds for 16 minutes? `go test -bench Lists -run xxx`. Filling the file
// takes a minute. The limit set for the device list is 200 ms.
// Measured on 2026-12-04: see "How many devices" in the README.
func BenchmarkLists(b *testing.B) {
	store, err := OpenStore(filepath.Join(b.TempDir(), "bench.db"))
	if err != nil {
		b.Fatal(err)
	}
	defer store.Close()
	cfg, _ := parseFlags(nil)
	const devices, batches = 500, 96
	start := noon.Add(-16 * time.Minute).UnixMilli()
	for seq := 1; seq <= batches; seq++ {
		for d := 0; d < devices; d++ {
			body := fmt.Sprintf(`{"k":"hello","v":1,"device":"sim-%03d","run":"r","seq":%d,"from_us":0,"to_us":10000000}`+"\n", d, seq)
			for row := 0; row < 6; row++ {
				body += sumLine(fmt.Sprint("client-", (d+row)%40), "server", "read", "ok", 100, 5000, 900+seq+row) + "\n"
			}
			batch, err := wire.Parse(strings.NewReader(body))
			if err != nil {
				b.Fatal(err)
			}
			if _, err := store.Ingest(batch, start+int64(seq)*10_000+int64(d)*20); err != nil {
				b.Fatal(err)
			}
		}
	}
	now := noon.UnixMilli() + 10_000
	b.Run("device list", func(b *testing.B) {
		for i := 0; i < b.N; i++ {
			rows, err := store.Devices(now, cfg, "")
			if err != nil || len(rows) != devices || rows[0].WorstUs == nil || rows[0].CallsPerS == 0 {
				b.Fatalf("%d rows, %v", len(rows), err)
			}
		}
	})
	b.Run("one device, as for a live event", func(b *testing.B) {
		for i := 0; i < b.N; i++ {
			rows, err := store.Devices(now, cfg, fmt.Sprintf("sim-%03d", i%devices))
			if err != nil || len(rows) != 1 || rows[0].WorstUs == nil {
				b.Fatalf("%d rows, %v", len(rows), err)
			}
		}
	})
	b.Run("fleet table", func(b *testing.B) {
		for i := 0; i < b.N; i++ {
			rows, err := store.FleetPairs(now - 15*minuteMs)
			if err != nil || len(rows) != 40 || rows[0].Devices == 0 {
				b.Fatalf("%d rows, %v", len(rows), err)
			}
		}
	})
}

// How long does storing one batch take? `go test -bench Ingest -run xxx`.
// The batch has 80 summary rows, about what a device played by
// tools/fleet_sim.sh sends: a whole recorded trace in one batch. An idle QEMU
// target sends about 15. 500 devices that each send every 10 seconds are 50 batches a
// second, so one must take well under 20 ms. What it took on 2026-12-04, on
// a PC whose disk is slow to sync: 40 ms while pair_devices had the client
// first in its key, 10 to 14 ms while SQLite checkpointed inside the commits,
// and about 2.5 ms once the server made its own checkpoints.
func BenchmarkIngest(b *testing.B) {
	store, err := OpenStore(filepath.Join(b.TempDir(), "bench.db"))
	if err != nil {
		b.Fatal(err)
	}
	defer store.Close()
	var body strings.Builder
	body.WriteString(`{"k":"hello","v":1,"device":"d","run":"r","seq":1,"from_us":0,"to_us":10000000,"release":"8.0.0","machine":"x86pc"}` + "\n")
	for i := 0; i < 80; i++ {
		body.WriteString(sumLine("client-"+string(rune('a'+i%20)), "server-"+string(rune('a'+i%7)), "read", []string{"ok", "ENOENT", "EAGAIN", "ETIMEDOUT"}[i%4], 10+i, 5000+i, 900+i) + "\n")
	}
	batch, err := wire.Parse(strings.NewReader(body.String()))
	if err != nil {
		b.Fatal(err)
	}
	devices := []string{}
	for i := 0; i < 500; i++ {
		devices = append(devices, "sim-"+string(rune('a'+i%26))+string(rune('a'+i/26)))
	}
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		batch.Hello.Device = devices[i%len(devices)]
		batch.Hello.Seq = int64(i/len(devices) + 1)
		if _, err := store.Ingest(batch, noon.UnixMilli()+int64(i)*20); err != nil {
			b.Fatal(err)
		}
	}
}
