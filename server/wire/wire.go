// Package wire reads what a device sends to the fleet server: one batch of
// JSON lines. The format is defined in docs/wire-format.md.
package wire

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"unicode/utf8"
)

// Version is the format version this server reads.
const Version = 1

// MaxBatchBytes is the biggest batch the server takes.
const MaxBatchBytes = 1 << 20

// MaxDeviceName and MaxRunID are the longest names the server takes.
const (
	MaxDeviceName = 64
	MaxRunID      = 32
)

// MaxCount and MaxMicros are the biggest numbers a summary row may hold: ten
// thousand million calls, and a hundred million million microseconds (three
// years). No real batch comes near. Bigger ones cannot be added up: two rows
// with 2^63-1 calls made the server's lists fail for every device.
const (
	MaxCount  = 10_000_000_000
	MaxMicros = 100_000_000_000_000
)

// ErrBadBatch: the batch is not in the format. The server answers 400, and
// the device must not send it again.
var ErrBadBatch = errors.New("bad batch")

// ErrTooBig: the batch is over MaxBatchBytes. It is an ErrBadBatch too.
var ErrTooBig = errors.New("batch too big")

// Hello is the first line of a batch: who sends, and which batch this is.
type Hello struct {
	V              int64  `json:"v"`
	Device         string `json:"device"`
	Run            string `json:"run"`
	Seq            int64  `json:"seq"`
	FromUs         int64  `json:"from_us"`
	ToUs           int64  `json:"to_us"`
	Release        string `json:"release"`
	Machine        string `json:"machine"`
	Lost           int64  `json:"lost"`
	Partial        int64  `json:"partial"`
	DroppedBatches int64  `json:"dropped_batches"`
	CallsInOther   int64  `json:"calls_in_other"`
	CallsLeftOut   int64  `json:"calls_left_out"`
	SlowUs         int64  `json:"slow_us"` // the device's limit for "slow". 0: an older msgscope, which does not say
	Tail           bool   `json:"tail"`
}

// Sum is the calls of one client, server, type and result, added up.
type Sum struct {
	Client  string `json:"client"`
	Server  string `json:"server"`
	Type    string `json:"type"`
	Result  string `json:"result"`
	N       int64  `json:"n"`
	TotalUs int64  `json:"total_us"`
	MaxUs   int64  `json:"max_us"`
}

// Open is a call that is blocked right now.
//
// The last five keys say where the call stands in its chain and whether it
// is in a deadlock. They are nil when the device did not send them: an older
// msgscope does not.
type Open struct {
	Client   string `json:"client"`
	Ctid     int64  `json:"ctid"`
	Server   string `json:"server"`
	AgeUs    int64  `json:"age_us"`
	Received bool   `json:"received"`
	ID       *int64 `json:"id"`       // the call's number in its run, from 1
	Parent   *int64 `json:"parent"`   // the call it was made inside; nil also for a top call
	Root     *int64 `json:"root"`     // the top call of its chain
	Stid     *int64 `json:"stid"`     // the server thread that has the message; nil when none has
	Deadlock *int64 `json:"deadlock"` // the number of the deadlock it is in, from 1; 0 for none
}

// Side is the client or the server of a call. Tid and Name are nil when the
// device did not know them.
type Side struct {
	Pid  int64   `json:"pid"`
	Tid  *int64  `json:"tid"`
	Name *string `json:"name"`
}

// Call is one call in full. A pointer is nil where the device sent null:
// "not known" stays "not known" and does not turn into 0.
type Call struct {
	T          string  `json:"t"`
	EndUs      int64   `json:"end_us"`
	Client     Side    `json:"client"`
	Server     Side    `json:"server"`
	WaitUs     *int64  `json:"wait_us"`
	ServiceUs  *int64  `json:"service_us"`
	TotalUs    int64   `json:"total_us"`
	Result     string  `json:"result"`
	Type       *string `json:"type"`
	TypeID     *int64  `json:"type_id"`
	OK         *bool   `json:"ok"`
	Status     *int64  `json:"status"`
	Errno      *int64  `json:"errno"`
	Error      *string `json:"error"`
	ID         *int64  `json:"id"`     // the call's number in its run, from 1. nil: an older msgscope
	Parent     *int64  `json:"parent"` // the call it was made inside; nil also for a top call
	Root       *int64  `json:"root"`   // the top call of its chain; its own id for a top call
	Guess      *bool   `json:"guess"`  // the device is not sure of the parent
	Handed     *bool   `json:"handed"` // another thread answered it: the calls inside it are guesses
	ShowType   string  `json:"show_type"`
	ShowResult string  `json:"show_result"`
}

// Batch is one request of a device.
type Batch struct {
	Hello Hello
	Sums  []Sum
	Opens []Open
	Calls []Call
}

// negative says whether one of the numbers is there and below 0.
func negative(numbers ...*int64) bool {
	for _, n := range numbers {
		if n != nil && *n < 0 {
			return true
		}
	}
	return false
}

func bad(format string, args ...any) error {
	return fmt.Errorf("%w: %s", ErrBadBatch, fmt.Sprintf(format, args...))
}

// Parse reads one batch: a hello line, then any number of sum, open and call
// lines. A line of a kind it does not know is skipped, and so is a key it
// does not know, so that a newer msgscope can talk to this server.
//
// An error that is ErrBadBatch means the batch itself is wrong. Any other
// error is a failed read.
func Parse(r io.Reader) (*Batch, error) {
	data, err := io.ReadAll(io.LimitReader(r, MaxBatchBytes+1))
	if err != nil {
		return nil, err
	}
	if len(data) > MaxBatchBytes {
		return nil, fmt.Errorf("%w: %w: more than %d bytes", ErrBadBatch, ErrTooBig, MaxBatchBytes)
	}

	b := &Batch{}
	sawHello := false
	for n := 1; len(data) > 0; n++ {
		line := data
		if i := bytes.IndexByte(data, '\n'); i >= 0 {
			line, data = data[:i], data[i+1:]
		} else {
			data = nil
		}
		line = bytes.TrimSpace(line)
		if len(line) == 0 {
			continue
		}

		var kind struct {
			K string `json:"k"`
		}
		if err := json.Unmarshal(line, &kind); err != nil {
			return nil, bad("line %d is not JSON", n)
		}
		if !sawHello && kind.K != "hello" {
			return nil, bad("the first line is not a hello line")
		}

		switch kind.K {
		case "hello":
			if sawHello {
				return nil, bad("line %d is a second hello line", n)
			}
			if err := json.Unmarshal(line, &b.Hello); err != nil {
				return nil, bad("the hello line: %v", err)
			}
			if err := checkHello(&b.Hello); err != nil {
				return nil, err
			}
			sawHello = true
		case "sum":
			var s Sum
			if err := json.Unmarshal(line, &s); err != nil {
				return nil, bad("line %d, a sum row: %v", n, err)
			}
			if s.N < 0 || s.TotalUs < 0 || s.MaxUs < 0 {
				return nil, bad("line %d, a sum row with a negative number", n)
			}
			if s.N > MaxCount || s.TotalUs > MaxMicros || s.MaxUs > MaxMicros {
				return nil, bad("line %d, a sum row with a number too big to be true", n)
			}
			b.Sums = append(b.Sums, s)
		case "open":
			var o Open
			if err := json.Unmarshal(line, &o); err != nil {
				return nil, bad("line %d, an open row: %v", n, err)
			}
			if negative(o.ID, o.Parent, o.Root, o.Stid, o.Deadlock) {
				return nil, bad("line %d, an open row with a negative id", n)
			}
			b.Opens = append(b.Opens, o)
		case "call":
			var c Call
			if err := json.Unmarshal(line, &c); err != nil {
				return nil, bad("line %d, a call line: %v", n, err)
			}
			if negative(c.ID, c.Parent, c.Root) {
				return nil, bad("line %d, a call line with a negative id", n)
			}
			b.Calls = append(b.Calls, c)
		}
	}
	if !sawHello {
		return nil, bad("the batch is empty")
	}
	return b, nil
}

func checkHello(h *Hello) error {
	if h.V != Version {
		return bad("format version %d, this server reads version %d", h.V, Version)
	}
	if n := utf8.RuneCountInString(h.Device); n < 1 || n > MaxDeviceName {
		return bad("the device name must have 1 to %d characters, it has %d", MaxDeviceName, n)
	}
	if h.Device == "." || h.Device == ".." {
		// A browser reads these two as "this folder" and "the folder above", however they
		// are written: the device's page at /device/NAME could never be opened.
		return bad("the device name cannot be %q", h.Device)
	}
	if n := utf8.RuneCountInString(h.Run); n < 1 || n > MaxRunID {
		return bad("the run id must have 1 to %d characters, it has %d", MaxRunID, n)
	}
	if h.Seq < 1 {
		return bad("the batch number must be 1 or more, it is %d", h.Seq)
	}
	return nil
}
