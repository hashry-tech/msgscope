package main

import (
	"testing"
	"time"
)

func TestFlagsDefaults(t *testing.T) {
	cfg, err := parseFlags(nil)
	if err != nil {
		t.Fatal(err)
	}
	want := Config{Listen: ":8080", Data: "msgscope.db", KeepSummaries: 30 * day, KeepCalls: 7 * day, LateAfter: 30 * time.Second, OfflineAfter: 5 * time.Minute}
	if cfg != want {
		t.Errorf("got %+v\nwant %+v", cfg, want)
	}

	cfg, err = parseFlags([]string{"--listen", "127.0.0.1:9000", "--data", "/tmp/x.db", "--keep-summaries", "90d", "--keep-calls", "36h",
		"--late-after", "1m", "--offline-after", "10m"})
	if err != nil {
		t.Fatal(err)
	}
	want = Config{Listen: "127.0.0.1:9000", Data: "/tmp/x.db", KeepSummaries: 90 * day, KeepCalls: 36 * time.Hour, LateAfter: time.Minute, OfflineAfter: 10 * time.Minute}
	if cfg != want {
		t.Errorf("got %+v\nwant %+v", cfg, want)
	}
}

func TestFlagsBadValues(t *testing.T) {
	bad := [][]string{
		{"--bogus"},
		{"extra"},
		{"--keep-summaries", "soon"},
		{"--keep-summaries", "0d"},
		{"--keep-calls", "-1d"},
		{"--keep-calls", "7"}, // a number with no unit: days? hours? say which
		{"--late-after", "0s"},
		{"--late-after", "10m", "--offline-after", "5m"}, // offline must come after late
		{"--data", ""},
		{"--listen", ""},
	}
	for _, args := range bad {
		if _, err := parseFlags(args); err == nil {
			t.Errorf("%v: taken, want an error", args)
		}
	}
}

func TestParseAge(t *testing.T) {
	good := map[string]time.Duration{"30d": 30 * day, "7d": 7 * day, "36h": 36 * time.Hour, "90m": 90 * time.Minute, "45s": 45 * time.Second, "1d12h": 36 * time.Hour}
	for text, want := range good {
		if got, err := parseAge(text); err != nil || got != want {
			t.Errorf("%q: got %v, %v; want %v", text, got, err, want)
		}
	}
	// the last three are more than a Duration holds: 213504d used to wrap round to 25 minutes
	for _, text := range []string{"", "d", "3", "3x", "1.5d", "-3d", "3 d", "213504d", "150000d", "99999999h"} {
		if _, err := parseAge(text); err == nil {
			t.Errorf("%q: taken, want an error", text)
		}
	}
}
