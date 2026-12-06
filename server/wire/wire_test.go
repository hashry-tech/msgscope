package wire

import (
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

const hello = `{"k":"hello","v":1,"device":"car-2","run":"r1","seq":1,"from_us":0,"to_us":10000000}` + "\n"

// The example of docs/wire-format.md, line for line.
func TestParseHandMadeBatch(t *testing.T) {
	f, err := os.Open("testdata/hand-made.ndjson")
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	b, err := Parse(f)
	if err != nil {
		t.Fatalf("Parse: %v", err)
	}

	h := b.Hello
	if h.V != 1 || h.Device != "car-2" || h.Run != "6751a3f2-00000a1c" || h.Seq != 12 {
		t.Errorf("hello: got %+v", h)
	}
	if h.FromUs != 8107359560 || h.ToUs != 8117359560 || h.Release != "8.0.0" || h.Machine != "x86pc" {
		t.Errorf("hello times and system: got %+v", h)
	}
	if h.Lost != 0 || h.Partial != 1 || h.DroppedBatches != 0 || h.Tail {
		t.Errorf("hello counts: got %+v", h)
	}

	if len(b.Sums) != 3 {
		t.Fatalf("sum rows: got %d, want 3", len(b.Sums))
	}
	if s := b.Sums[0]; s.Client != "demo_client" || s.Server != "demo_server" || s.Type != "0x200" || s.Result != "ok" || s.N != 5 || s.TotalUs != 254763 || s.MaxUs != 51190 {
		t.Errorf("first sum row: got %+v", s)
	}
	if s := b.Sums[2]; s.Result != "ENOENT" || s.N != 36 {
		t.Errorf("third sum row: got %+v", s)
	}

	if len(b.Opens) != 1 {
		t.Fatalf("open rows: got %d, want 1", len(b.Opens))
	}
	if o := b.Opens[0]; o.Client != "demo_client" || o.Ctid != 1 || o.Server != "demo_server" || o.AgeUs != 2400000 || !o.Received {
		t.Errorf("open row: got %+v", o)
	}

	if len(b.Calls) != 2 {
		t.Fatalf("call lines: got %d, want 2", len(b.Calls))
	}
	c := b.Calls[0]
	if c.Client.Name == nil || *c.Client.Name != "demo_client" || c.Client.Tid == nil || *c.Client.Tid != 1 {
		t.Errorf("first call, client: got %+v", c.Client)
	}
	if c.WaitUs == nil || *c.WaitUs != 0 || c.ServiceUs == nil || *c.ServiceUs != 51864 || c.TotalUs != 51865 {
		t.Errorf("first call, times: got wait %v service %v total %d", c.WaitUs, c.ServiceUs, c.TotalUs)
	}
	if c.Result != "reply" || c.ShowType != "0x200" || c.ShowResult != "ok" || c.EndUs != 8107359560 {
		t.Errorf("first call: got %+v", c)
	}
	// what is not known is null, and stays "not known" here: not zero
	c = b.Calls[1]
	if c.Server.Tid != nil || c.WaitUs != nil || c.ServiceUs != nil {
		t.Errorf("second call: a null came out as a value: tid %v wait %v service %v", c.Server.Tid, c.WaitUs, c.ServiceUs)
	}
	if c.Result != "unblocked" || c.ShowResult != "ETIMEDOUT" || c.TotalUs != 100900 {
		t.Errorf("second call: got %+v", c)
	}
}

// The batches the real msgscope made from the recorded trace t9a, replayed
// with --push-every 1 --device replay-t9a. Both sides are tested on these
// bytes: the C side made them, this side reads them.
func TestParseBatchesMadeByMsgscope(t *testing.T) {
	files, err := filepath.Glob("testdata/msgscope-t9a-*.ndjson")
	if err != nil || len(files) != 4 {
		t.Fatalf("want the 4 batches of t9a in testdata, got %d (%v)", len(files), err)
	}
	seen := map[int64]bool{}
	var calls, demoInFull int64
	run := ""
	for _, name := range files {
		f, err := os.Open(name)
		if err != nil {
			t.Fatal(err)
		}
		b, err := Parse(f)
		f.Close()
		if err != nil {
			t.Fatalf("%s: %v", name, err)
		}
		h := b.Hello
		if h.Device != "replay-t9a" || h.Release != "8.0.0" || h.Machine != "x86pc" || h.Tail {
			t.Errorf("%s: hello %+v", name, h)
		}
		if run == "" {
			run = h.Run
		}
		if h.Run != run {
			t.Errorf("%s: run %q, the other batches have %q", name, h.Run, run)
		}
		if seen[h.Seq] || h.Seq < 1 || h.Seq > 4 {
			t.Errorf("%s: batch number %d", name, h.Seq)
		}
		seen[h.Seq] = true
		if h.ToUs < h.FromUs || h.Lost != 0 || h.DroppedBatches != 0 || h.CallsInOther != 0 || h.CallsLeftOut != 0 {
			t.Errorf("%s: hello %+v", name, h)
		}
		for _, s := range b.Sums {
			calls += s.N
			if s.Client == "" || s.Server == "" || s.Type == "" || s.Result == "" || s.N < 1 || s.MaxUs > s.TotalUs {
				t.Errorf("%s: sum row %+v", name, s)
			}
		}
		for _, c := range b.Calls {
			if c.Client.Name != nil && *c.Client.Name == "demo_client" && c.Server.Name != nil && *c.Server.Name == "demo_server" {
				demoInFull++
				if c.ShowType != "0x200" || c.ShowResult != "ok" || c.TotalUs < 50000 || c.TotalUs > 52000 || c.OK == nil || !*c.OK {
					t.Errorf("%s: the demo's call %+v", name, c)
				}
			}
		}
	}
	if calls != 467 {
		t.Errorf("the summary rows hold %d calls, the trace has 467", calls)
	}
	if demoInFull != 5 {
		t.Errorf("%d calls of the demo in full, want its 5 calls of 50 ms", demoInFull)
	}
}

// From the recorded trace t9b: a call that timed out before the server took it.
func TestParseACallWithNoReply(t *testing.T) {
	f, err := os.Open("testdata/msgscope-t9b-timeout.ndjson")
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	b, err := Parse(f)
	if err != nil {
		t.Fatalf("Parse: %v", err)
	}
	if len(b.Calls) != 1 {
		t.Fatalf("call lines: got %d, want 1", len(b.Calls))
	}
	c := b.Calls[0]
	if c.Result != "unblocked" || c.ShowResult != "ETIMEDOUT" || c.ShowType != "0x200" {
		t.Errorf("got %+v", c)
	}
	if c.Server.Tid != nil || c.WaitUs != nil || c.ServiceUs != nil {
		t.Errorf("the server never took it: tid %v, wait %v, service %v should all be unknown", c.Server.Tid, c.WaitUs, c.ServiceUs)
	}
	if c.OK == nil || *c.OK || c.Errno == nil || *c.Errno != 260 || c.Error == nil || *c.Error != "ETIMEDOUT" || c.Status != nil {
		t.Errorf("result code: ok %v errno %v error %v status %v", c.OK, c.Errno, c.Error, c.Status)
	}
	if c.TotalUs < 100000 || c.TotalUs > 102000 {
		t.Errorf("total %d us, the client printed 101.1 ms", c.TotalUs)
	}
	// and the same call is in the summary, as one row of its own
	found := false
	for _, s := range b.Sums {
		if s.Client == "demo_client" && s.Server == "demo_server" && s.Result == "ETIMEDOUT" && s.N == 1 {
			found = true
		}
	}
	if !found {
		t.Error("no summary row for the call that timed out")
	}
}

// A newer msgscope may send lines and keys this server does not know.
func TestParseSkipsWhatItDoesNotKnow(t *testing.T) {
	body := hello +
		`{"k":"from-the-future","x":[1,2,3]}` + "\n" +
		`{"k":"sum","client":"a","server":"b","type":"read","result":"ok","n":2,"total_us":10,"max_us":7,"a_new_key":true}` + "\n" +
		"\n" // an empty line at the end is fine
	b, err := Parse(strings.NewReader(body))
	if err != nil {
		t.Fatalf("Parse: %v", err)
	}
	if len(b.Sums) != 1 || b.Sums[0].N != 2 || len(b.Calls) != 0 || len(b.Opens) != 0 {
		t.Errorf("got %d sums, %d calls, %d opens", len(b.Sums), len(b.Calls), len(b.Opens))
	}
}

func TestParseHelloOnly(t *testing.T) { // a device with nothing to report still says it is there
	b, err := Parse(strings.NewReader(hello))
	if err != nil {
		t.Fatalf("Parse: %v", err)
	}
	if b.Hello.Device != "car-2" || len(b.Sums) != 0 {
		t.Errorf("got %+v", b)
	}
}

func TestParseRefusesBadBatches(t *testing.T) {
	long := strings.Repeat("x", 65)
	cases := []struct{ name, body string }{
		{"empty body", ""},
		{"not JSON", "this is not a batch\n"},
		{"first line is not hello", `{"k":"sum","client":"a","server":"b","type":"-","result":"ok","n":1,"total_us":1,"max_us":1}` + "\n"},
		{"another version", `{"k":"hello","v":2,"device":"car-2","run":"r1","seq":1}` + "\n"},
		{"no version", `{"k":"hello","device":"car-2","run":"r1","seq":1}` + "\n"},
		{"no device name", `{"k":"hello","v":1,"device":"","run":"r1","seq":1}` + "\n"},
		{"device name too long", `{"k":"hello","v":1,"device":"` + long + `","run":"r1","seq":1}` + "\n"},
		{"no run id", `{"k":"hello","v":1,"device":"car-2","run":"","seq":1}` + "\n"},
		{"batch number 0", `{"k":"hello","v":1,"device":"car-2","run":"r1","seq":0}` + "\n"},
		{"a broken line after the hello", hello + `{"k":"sum","client":` + "\n"},
		{"a sum row with a negative count", hello + `{"k":"sum","client":"a","server":"b","type":"-","result":"ok","n":-1,"total_us":1,"max_us":1}` + "\n"},
		{"two hello lines", hello + hello},
	}
	for _, c := range cases {
		if _, err := Parse(strings.NewReader(c.body)); err == nil {
			t.Errorf("%s: Parse took it, want an error", c.name)
		} else if !errors.Is(err, ErrBadBatch) {
			t.Errorf("%s: got %v, want an error that is ErrBadBatch", c.name, err)
		}
	}
}

func TestParseRefusesABatchOverTheLimit(t *testing.T) {
	row := `{"k":"sum","client":"a","server":"b","type":"read","result":"ok","n":1,"total_us":1,"max_us":1}` + "\n"
	body := hello + strings.Repeat(row, MaxBatchBytes/len(row)+1)
	if _, err := Parse(strings.NewReader(body)); !errors.Is(err, ErrTooBig) {
		t.Errorf("got %v, want ErrTooBig", err)
	}
	// just under the limit is fine
	body = hello + strings.Repeat(row, (MaxBatchBytes-len(hello))/len(row))
	if _, err := Parse(strings.NewReader(body)); err != nil {
		t.Errorf("a batch under the limit: %v", err)
	}
}
