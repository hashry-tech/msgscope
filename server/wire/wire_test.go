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
	if o := b.Opens[0]; o.ID == nil || *o.ID != 4711 || o.Parent != nil || o.Root == nil || *o.Root != 4711 || o.Stid == nil || *o.Stid != 1 || o.Deadlock == nil || *o.Deadlock != 0 {
		t.Errorf("open row, its chain keys: got %+v", o)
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
	if c.ID == nil || *c.ID != 4702 || c.Parent != nil || c.Root == nil || *c.Root != 4702 || c.Guess == nil || *c.Guess || c.Handed == nil || *c.Handed {
		t.Errorf("first call, its chain keys: got %+v", c)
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

func parseFile(t *testing.T, name string) *Batch {
	t.Helper()
	f, err := os.Open(name)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	b, err := Parse(f)
	if err != nil {
		t.Fatalf("%s: %v", name, err)
	}
	return b
}

func nameOf(s Side) string {
	if s.Name == nil {
		return ""
	}
	return *s.Name
}

// Batches the real msgscope made from the recorded traces t15a and t15b:
// demo_client calls demo_relay, which calls demo_server before it answers.
// In t15b the server calls the relay back, and nothing can move.
func TestParseChainKeys(t *testing.T) {
	// The chain: five slow calls, each sent with the call made inside it.
	b := parseFile(t, "testdata/chain.ndjson")
	byID := map[int64]Call{}
	for _, c := range b.Calls {
		if c.ID == nil || *c.ID < 1 || c.Root == nil || c.Guess == nil || c.Handed == nil {
			t.Fatalf("a call line without its chain keys: %+v", c)
		}
		if _, twice := byID[*c.ID]; twice {
			t.Errorf("call %d is in the batch twice", *c.ID)
		}
		byID[*c.ID] = c
	}
	tops, inside := 0, 0
	for _, c := range b.Calls {
		switch {
		case nameOf(c.Client) == "demo_client" && nameOf(c.Server) == "demo_relay":
			tops++
			if c.Parent != nil || *c.Root != *c.ID || *c.Handed {
				t.Errorf("the client's call is a top call: got parent %v root %d handed %v", c.Parent, *c.Root, *c.Handed)
			}
		case nameOf(c.Client) == "demo_relay" && nameOf(c.Server) == "demo_server":
			inside++
			if c.Parent == nil {
				t.Fatalf("the relay's call has no parent: %+v", c)
			}
			top, ok := byID[*c.Parent]
			if !ok || nameOf(top.Client) != "demo_client" || *c.Root != *c.Parent || *c.Guess {
				t.Errorf("the relay's call %d: parent %d (in the batch: %v), root %d, guess %v", *c.ID, *c.Parent, ok, *c.Root, *c.Guess)
			}
			if ok && (c.TotalUs >= top.TotalUs || c.EndUs > top.EndUs) {
				t.Errorf("call %d took %d us inside a call of %d us", *c.ID, c.TotalUs, top.TotalUs)
			}
		}
	}
	if tops != 5 || inside != 5 {
		t.Errorf("got %d top calls and %d calls inside them, want 5 and 5", tops, inside)
	}

	// The deadlock: three blocked calls, one inside the other, all marked.
	b = parseFile(t, "testdata/deadlock.ndjson")
	if len(b.Opens) != 3 {
		t.Fatalf("open rows: got %d, want the 3 calls of the deadlock", len(b.Opens))
	}
	open := map[string]Open{}
	for _, o := range b.Opens {
		if o.ID == nil || o.Root == nil || o.Deadlock == nil || *o.Deadlock != 1 {
			t.Fatalf("an open row without its keys, or not in deadlock 1: %+v", o)
		}
		open[o.Client] = o
	}
	client, relay, server := open["demo_client"], open["demo_relay"], open["demo_server"]
	if client.Parent != nil || relay.Parent == nil || *relay.Parent != *client.ID || server.Parent == nil || *server.Parent != *relay.ID {
		t.Errorf("the three calls are not one inside the other: %+v %+v %+v", client, relay, server)
	}
	if *relay.Root != *client.ID || *server.Root != *client.ID {
		t.Errorf("roots: got %d and %d, want %d", *relay.Root, *server.Root, *client.ID)
	}
	if client.Stid == nil || *client.Stid != 1 || !client.Received {
		t.Errorf("the relay's thread 1 has the client's message: got %+v", client)
	}
	if server.Stid != nil || server.Received {
		t.Errorf("nobody took the server's message to the relay: got stid %v received %v", server.Stid, server.Received)
	}

	// When the server was slain: the three calls end, and come as one tree.
	b = parseFile(t, "testdata/deadlock-over.ndjson")
	if len(b.Opens) != 0 {
		t.Errorf("open rows after the deadlock: got %d, want 0", len(b.Opens))
	}
	ended := 0
	for _, c := range b.Calls {
		if c.Root != nil && *c.Root == *client.ID {
			ended++
		}
	}
	if ended != 3 {
		t.Errorf("%d call lines belong to the tree of call %d, want 3", ended, *client.ID)
	}
}

// An older msgscope sends none of the chain keys. Its batches are read as before.
func TestParseBatchWithoutChainKeys(t *testing.T) {
	files, _ := filepath.Glob("testdata/msgscope-t9*.ndjson")
	if len(files) != 5 {
		t.Fatalf("want the 5 batches of an older msgscope in testdata, got %d", len(files))
	}
	calls := 0
	for _, name := range files {
		b := parseFile(t, name)
		for _, c := range b.Calls {
			calls++
			if c.ID != nil || c.Parent != nil || c.Root != nil || c.Guess != nil || c.Handed != nil {
				t.Errorf("%s: a key that was not sent came out as a value: %+v", name, c)
			}
		}
		for _, o := range b.Opens {
			if o.ID != nil || o.Parent != nil || o.Root != nil || o.Stid != nil || o.Deadlock != nil {
				t.Errorf("%s: an open row: %+v", name, o)
			}
		}
	}
	if calls == 0 {
		t.Error("the old batches hold no call line")
	}
}

func TestParseRefusesNegativeIds(t *testing.T) {
	call := `{"k":"call","t":"02:10:16.359","end_us":1,"client":{"pid":1,"tid":1,"name":"a"},"server":{"pid":2,"tid":1,"name":"b"},"total_us":1,"result":"reply",%s"show_type":"-","show_result":"reply"}` + "\n"
	open := `{"k":"open","client":"a","ctid":1,"server":"b","age_us":5,"received":true,%s"deadlock":0}` + "\n"
	cases := []struct{ name, body string }{
		{"a call with a negative id", strings.Replace(call, "%s", `"id":-1,"parent":null,"root":1,`, 1)},
		{"a call with a negative parent", strings.Replace(call, "%s", `"id":2,"parent":-1,"root":1,`, 1)},
		{"a call with a negative root", strings.Replace(call, "%s", `"id":2,"parent":1,"root":-7,`, 1)},
		{"an open row with a negative id", strings.Replace(open, "%s", `"id":-3,"parent":null,"root":1,"stid":1,`, 1)},
		{"an open row with a negative thread", strings.Replace(open, "%s", `"id":3,"parent":null,"root":3,"stid":-1,`, 1)},
		{"an open row with a negative deadlock", strings.Replace(strings.Replace(open, "%s", `"id":3,"parent":null,"root":3,"stid":1,`, 1), `"deadlock":0`, `"deadlock":-1`, 1)},
	}
	for _, c := range cases {
		if _, err := Parse(strings.NewReader(hello + c.body)); !errors.Is(err, ErrBadBatch) {
			t.Errorf("%s: got %v, want an error that is ErrBadBatch", c.name, err)
		}
	}
	// the same lines with proper numbers are taken
	good := hello + strings.Replace(call, "%s", `"id":2,"parent":1,"root":1,"guess":true,"handed":false,`, 1) +
		strings.Replace(open, "%s", `"id":3,"parent":null,"root":3,"stid":null,`, 1)
	b, err := Parse(strings.NewReader(good))
	if err != nil {
		t.Fatalf("a batch with proper ids: %v", err)
	}
	if c := b.Calls[0]; c.ID == nil || *c.ID != 2 || c.Parent == nil || *c.Parent != 1 || c.Guess == nil || !*c.Guess || c.Handed == nil || *c.Handed {
		t.Errorf("the call: got %+v", c)
	}
	if o := b.Opens[0]; o.ID == nil || *o.ID != 3 || o.Parent != nil || o.Stid != nil || o.Deadlock == nil || *o.Deadlock != 0 {
		t.Errorf("the open row: got %+v", o)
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
