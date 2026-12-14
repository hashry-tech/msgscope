// msgscope-server: the fleet viewer's server.
//
// Devices run `msgscope --push http://<this machine>:8080`. This program takes
// their batches (POST /ingest), keeps them in one SQLite file, and serves the
// page that shows them. Phase 1: plain HTTP, no login. Run it on a network
// you trust.
package main

import (
	"context"
	"errors"
	"flag"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"syscall"
	"time"
)

// Config is what the server is started with.
type Config struct {
	Listen        string        // the address to listen on
	Data          string        // the SQLite file
	KeepSummaries time.Duration // summary rows older than this are deleted
	KeepCalls     time.Duration // single calls older than this are deleted
	LateAfter     time.Duration // a device that has not sent for this long is "late"
	OfflineAfter  time.Duration // ... and for this long, "offline"
	NoMCP         bool          // --no-mcp: the address for AI assistants is off
}

const usage = `msgscope-server: one page for many devices that run msgscope --push

usage: msgscope-server [--listen ADDR] [--data FILE] [--keep-summaries AGE] [--keep-calls AGE]
                       [--late-after AGE] [--offline-after AGE] [--no-mcp]

  --listen ADDR          where to listen. Without it: :8080, on every address of this machine
  --data FILE            the data file. Without it: msgscope.db, in the folder it is started in
  --keep-summaries AGE   delete summary rows older than this. Without it: 30d
  --keep-calls AGE       delete single calls older than this. Without it: 7d
  --late-after AGE       a device that has not sent for this long is shown as late. Without it: 30s
  --offline-after AGE    ... and as offline after this long. Without it: 5m
  --no-mcp               turn off /mcp, the address where an AI assistant can read the data

An AGE is a number and a unit: 30d, 36h, 90m, 45s.
There is no login and no encryption: anyone who can reach the port can read and send.
/mcp speaks the Model Context Protocol. An assistant that is given the address can list devices,
slow calls with their chains, and deadlocks. It can only read: nothing there changes anything.
`

// parseAge reads "30d", "36h", "90m", "45s", or several in a row: "1d12h".
func parseAge(text string) (time.Duration, error) {
	units := map[byte]time.Duration{'d': 24 * time.Hour, 'h': time.Hour, 'm': time.Minute, 's': time.Second}
	var total time.Duration
	parts := 0
	for i := 0; i < len(text); parts++ {
		start := i
		var n int64
		for ; i < len(text) && text[i] >= '0' && text[i] <= '9'; i++ {
			if n > 1_000_000 {
				return 0, fmt.Errorf("%q is too long a time", text)
			}
			n = n*10 + int64(text[i]-'0')
		}
		if i == start || i == len(text) {
			return 0, fmt.Errorf("%q is not a time like 30d, 36h, 90m or 45s", text)
		}
		unit, ok := units[text[i]]
		if !ok {
			return 0, fmt.Errorf("%q is not a time like 30d, 36h, 90m or 45s", text)
		}
		// 100 years is the most: a Duration holds 292, and more than it holds wraps round
		// to something small. `--keep-summaries 213504d` came out as 25 minutes.
		const most = 100 * 365 * 24 * time.Hour
		if n > int64(most/unit) || total+time.Duration(n)*unit > most {
			return 0, fmt.Errorf("%q is too long a time", text)
		}
		total += time.Duration(n) * unit
		i++
	}
	if parts == 0 {
		return 0, fmt.Errorf("a time is missing: write it like 30d, 36h, 90m or 45s")
	}
	return total, nil
}

func parseFlags(args []string) (Config, error) {
	var cfg Config
	var keepSums, keepCalls, late, offline string
	fs := flag.NewFlagSet("msgscope-server", flag.ContinueOnError)
	fs.SetOutput(io.Discard) // main prints the error and the usage
	fs.StringVar(&cfg.Listen, "listen", ":8080", "")
	fs.StringVar(&cfg.Data, "data", "msgscope.db", "")
	fs.StringVar(&keepSums, "keep-summaries", "30d", "")
	fs.StringVar(&keepCalls, "keep-calls", "7d", "")
	fs.StringVar(&late, "late-after", "30s", "")
	fs.StringVar(&offline, "offline-after", "5m", "")
	fs.BoolVar(&cfg.NoMCP, "no-mcp", false, "")
	if err := fs.Parse(args); err != nil {
		return Config{}, err
	}
	if fs.NArg() > 0 {
		return Config{}, fmt.Errorf("%q is not a flag", fs.Arg(0))
	}
	if cfg.Listen == "" {
		return Config{}, errors.New("--listen needs an address like :8080")
	}
	if cfg.Data == "" {
		return Config{}, errors.New("--data needs a file name")
	}
	for _, f := range []struct {
		name, text string
		into       *time.Duration
	}{{"--keep-summaries", keepSums, &cfg.KeepSummaries}, {"--keep-calls", keepCalls, &cfg.KeepCalls},
		{"--late-after", late, &cfg.LateAfter}, {"--offline-after", offline, &cfg.OfflineAfter}} {
		age, err := parseAge(f.text)
		if err != nil {
			return Config{}, fmt.Errorf("%s: %w", f.name, err)
		}
		if age <= 0 {
			return Config{}, fmt.Errorf("%s must be more than nothing", f.name)
		}
		*f.into = age
	}
	if cfg.OfflineAfter <= cfg.LateAfter {
		return Config{}, errors.New("--offline-after must be longer than --late-after: a device is late first, then offline")
	}
	return cfg, nil
}

func main() {
	log.SetFlags(log.Ldate | log.Ltime)
	log.SetPrefix("msgscope-server: ")

	cfg, err := parseFlags(os.Args[1:])
	if errors.Is(err, flag.ErrHelp) {
		fmt.Print(usage)
		return
	}
	if err != nil {
		fmt.Fprintf(os.Stderr, "msgscope-server: %v\n\n%s", err, usage)
		os.Exit(2)
	}

	store, err := OpenStore(cfg.Data)
	if err != nil {
		fmt.Fprintf(os.Stderr, "msgscope-server: %v\n", err)
		os.Exit(1)
	}
	defer store.Close()
	app := &App{store: store, now: time.Now, cfg: cfg, hub: newHub(), tails: newTails(), web: packedPage()}
	if app.web == nil {
		log.Printf("this binary was built without the page: build both with `make web server`")
	}

	ln, err := net.Listen("tcp", cfg.Listen)
	if err != nil {
		fmt.Fprintf(os.Stderr, "msgscope-server: cannot listen on %s: %v\n", cfg.Listen, err)
		store.Close()
		os.Exit(1)
	}
	_, port, _ := net.SplitHostPort(ln.Addr().String())
	log.Printf("listening on %s, data in %s", ln.Addr(), cfg.Data)
	log.Printf("devices send to http://<this machine>:%s    the page: http://localhost:%s/", port, port)
	if cfg.NoMCP {
		log.Printf("AI assistants: off (--no-mcp)")
	} else {
		log.Printf("AI assistants: http://<this machine>:%s/mcp (read-only)", port)
	}

	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM) // Ctrl+C ends it cleanly
	defer stop()
	go app.runRetention(ctx, time.Hour)

	srv := &http.Server{Handler: app.routes(), ReadHeaderTimeout: 5 * time.Second, ReadTimeout: 30 * time.Second}
	served := make(chan error, 1)
	go func() { served <- srv.Serve(ln) }()

	select {
	case err := <-served:
		log.Printf("stopped: %v", err)
	case <-ctx.Done():
		log.Printf("stopping")
		end, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		app.hub.close() // open live streams end now: Shutdown would wait for them
		srv.Shutdown(end)
	}
}
