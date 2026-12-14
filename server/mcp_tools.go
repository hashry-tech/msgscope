package main

import (
	"encoding/json"
	"fmt"
	"math"
	"strings"
)

// The six tools of /mcp. Each only reads, through the functions of the Store
// that the page's own API uses: no SQL of its own, and nothing that writes.
//
// A tool's answer is one JSON object. Times say their unit in the key: _us is
// microseconds, _ms is milliseconds since 1970.

// toolError is a mistake in a call that the model can mend: a device that is
// not there, a number out of range. It goes back as a tool result with
// isError, as a sentence that says what to do.
type toolError string

func (e toolError) Error() string { return string(e) }

// One argument of a tool. kind is "string" or "integer"; an integer has a range and may have a default.
type toolParam struct {
	name, kind, about string
	required          bool
	least, most, std  int64
}

type toolDef struct {
	Name        string         `json:"name"`
	Title       string         `json:"title"`
	Description string         `json:"description"`
	InputSchema map[string]any `json:"inputSchema"`
	Annotations map[string]any `json:"annotations"`

	params []toolParam
	run    func(a *App, args toolArgs) (map[string]any, error)
}

// The arguments of one call, checked against the tool's own list.
type toolArgs struct {
	text map[string]string
	num  map[string]int64
}

const (
	overviewPairs   = 20 // pairs device_overview gives
	blockedDevices  = 50 // devices blocked_now lists when none is named
	fleetPairsMost  = 200
	slowCallsMost   = 50
	slowCallsStd    = 20
	callIDMost      = 1 << 53 // the biggest whole number every JSON reader keeps exact
	minutesStd      = defaultMinutes
	guessMeans      = "guess true: msgscope is not sure this call was made inside the one above it."
	deadlockMeans   = "Only a timeout, a signal or the end of a program can end this."
	deviceParamText = "The device's name, as list_devices gives it."
)

func newTool(name, title, about string, run func(*App, toolArgs) (map[string]any, error), params ...toolParam) toolDef {
	props, required := map[string]any{}, []string{}
	for _, p := range params {
		prop := map[string]any{"type": p.kind, "description": p.about}
		if p.kind == "integer" {
			prop["minimum"], prop["maximum"] = p.least, p.most
			if !p.required {
				prop["default"] = p.std
			}
		}
		props[p.name] = prop
		if p.required {
			required = append(required, p.name)
		}
	}
	schema := map[string]any{"type": "object", "properties": props, "additionalProperties": false}
	if len(required) > 0 {
		schema["required"] = required
	}
	return toolDef{Name: name, Title: title, Description: about, InputSchema: schema,
		// It reads this server's own data and nothing else, and changes nothing.
		Annotations: map[string]any{"title": title, "readOnlyHint": true, "openWorldHint": false},
		params:      params, run: run}
}

func deviceParam(required bool) toolParam {
	return toolParam{name: "device", kind: "string", about: deviceParamText, required: required}
}

func minutesParam() toolParam {
	return toolParam{name: "minutes", kind: "integer", about: "How far to look back, in minutes.", least: 1, most: maxMinutes, std: minutesStd}
}

// mcpTools is the list tools/list gives, always in this order: a client may cache it.
var mcpTools = []toolDef{
	newTool("list_devices", "List devices",
		"Every device that sends to this server, the worst first: its state (online, late, offline), calls per second, the share of failed calls, "+
			"its longest call of the last 15 minutes, how many calls are blocked now, and how many of those are in a deadlock. Start here.",
		toolListDevices),
	newTool("device_overview", "Device overview",
		"One device: its row as in list_devices, and its 20 slowest kinds of call (client, server, type, result) over the last minutes, with count, average and longest time.",
		toolDeviceOverview, deviceParam(true), minutesParam()),
	newTool("slow_calls", "Slow calls",
		"The newest calls a device sent in full: calls that were slow or got no reply. Each has an id, and where its time went: the slowest part of the chain of calls "+
			"its server made while it worked on it. Give an id to call_chain to see the whole chain.",
		toolSlowCalls, deviceParam(true),
		toolParam{name: "limit", kind: "integer", about: "How many calls at most.", least: 1, most: slowCallsMost, std: slowCallsStd}),
	newTool("call_chain", "Call chain",
		"The whole chain of one call: the call, and under it every call its server made while it held the message, and so on. "+
			"Each line has its own time (its total less the calls inside it) and its share of the top call's time, so you can say which server used the time.",
		toolCallChain, deviceParam(true),
		toolParam{name: "call", kind: "integer", about: "The id of a call, as slow_calls gives it. Any call of the chain will do.", required: true, least: 1, most: callIDMost}),
	newTool("blocked_now", "Blocked calls and deadlocks",
		"The calls that were blocked at the end of each device's newest batch, and its deadlocks: groups of calls that block each other and can never end by themselves. "+
			"For one device, or without a name for every device that has a blocked call.",
		toolBlockedNow, deviceParam(false)),
	newTool("fleet_pairs", "Calls across the fleet",
		"All devices added up: per client, server and type of call, on how many devices it was seen, how many calls, how many failed, the average and the longest time. The slowest first.",
		toolFleetPairs, minutesParam(),
		toolParam{name: "limit", kind: "integer", about: "How many rows at most.", least: 1, most: fleetPairsMost, std: overviewPairs}),
}

func findTool(name string) *toolDef {
	for i := range mcpTools {
		if mcpTools[i].Name == name {
			return &mcpTools[i]
		}
	}
	return nil
}

// callTool checks the arguments against the tool's list and runs it.
func (a *App) callTool(t *toolDef, raw map[string]json.RawMessage) (map[string]any, error) {
	args := toolArgs{text: map[string]string{}, num: map[string]int64{}}
	names := []string{}
	for _, p := range t.params {
		names = append(names, p.name)
	}
	for key := range raw {
		known := false
		for _, n := range names {
			known = known || n == key
		}
		if !known {
			takes := "It takes no arguments."
			if len(names) > 0 {
				takes = "It takes: " + strings.Join(names, ", ") + "."
			}
			return nil, toolError(fmt.Sprintf("The tool %s has no argument %q. %s", t.Name, key, takes))
		}
	}
	for _, p := range t.params {
		value, given := raw[p.name]
		if !given || string(value) == "null" {
			if p.required {
				return nil, toolError(fmt.Sprintf("The argument %q is needed. %s", p.name, p.about))
			}
			if p.kind == "integer" {
				args.num[p.name] = p.std
			}
			continue
		}
		switch p.kind {
		case "string":
			var s string
			if err := json.Unmarshal(value, &s); err != nil || s == "" {
				return nil, toolError(fmt.Sprintf("The argument %q must be text. %s", p.name, p.about))
			}
			args.text[p.name] = s
		case "integer":
			var f float64
			if err := json.Unmarshal(value, &f); err != nil || f != math.Trunc(f) || f < float64(p.least) || f > float64(p.most) {
				if p.most == callIDMost {
					return nil, toolError(fmt.Sprintf("The argument %q must be a whole number of %d or more. %s", p.name, p.least, p.about))
				}
				return nil, toolError(fmt.Sprintf("The argument %q must be a whole number from %d to %d.", p.name, p.least, p.most))
			}
			args.num[p.name] = int64(f)
		}
	}
	return t.run(a, args)
}

// device finds the device a tool was asked about.
func (a *App) toolDevice(name string, nowMs int64) (DeviceRow, error) {
	rows, err := a.store.Devices(nowMs, a.cfg, name)
	if err != nil {
		return DeviceRow{}, err
	}
	if len(rows) == 0 {
		return DeviceRow{}, toolError(fmt.Sprintf("No device is named %q. Call list_devices first: it gives the names.", name))
	}
	return rows[0], nil
}

func toolListDevices(a *App, _ toolArgs) (map[string]any, error) {
	now := a.now().UnixMilli()
	devices, err := a.store.Devices(now, a.cfg, "")
	if err != nil {
		return nil, err
	}
	return map[string]any{"now_ms": now, "devices": devices}, nil
}

func toolDeviceOverview(a *App, args toolArgs) (map[string]any, error) {
	now := a.now().UnixMilli()
	d, err := a.toolDevice(args.text["device"], now)
	if err != nil {
		return nil, err
	}
	minutes := args.num["minutes"]
	pairs, err := a.store.Pairs(d.id, now-minutes*60*1000)
	if err != nil {
		return nil, err
	}
	return map[string]any{"now_ms": now, "device": d, "minutes": minutes,
		"pairs": pairs[:min(len(pairs), overviewPairs)], "pairs_in_all": len(pairs)}, nil
}

// One line of a chain, for call_chain and for the slowest part in slow_calls.
func chainLine(c *CallRow, slowest bool) map[string]any {
	return map[string]any{"id": c.ID, "depth": c.Depth, "t_ms": c.TMs, "client": c.Client, "ctid": c.Ctid, "server": c.Server, "stid": c.Stid,
		"type": c.Type, "result": c.Result, "wait_us": c.WaitUs, "service_us": c.ServiceUs, "total_us": c.TotalUs,
		"own_us": c.OwnUs, "share": c.Share, "guess": c.Guess, "slowest_part": slowest}
}

// slowestOf: where a tree spent the most time: the row with the largest own time. -1 for a call with no tree.
func slowestOf(tree []CallRow) int {
	if len(tree) < 2 {
		return -1
	}
	most := 0
	for i := range tree {
		if tree[i].OwnUs > tree[most].OwnUs {
			most = i
		}
	}
	return most
}

func toolSlowCalls(a *App, args toolArgs) (map[string]any, error) {
	now := a.now().UnixMilli()
	d, err := a.toolDevice(args.text["device"], now)
	if err != nil {
		return nil, err
	}
	rows, err := a.store.Calls(d.id, int(args.num["limit"])) // trees: the limit counts top calls
	if err != nil {
		return nil, err
	}
	calls := []map[string]any{}
	for start := 0; start < len(rows); {
		end := start + 1
		for end < len(rows) && rows[end].Depth > 0 {
			end++
		}
		top, tree := &rows[start], rows[start:end]
		call := map[string]any{"id": top.ID, "t_ms": top.TMs, "client": top.Client, "ctid": top.Ctid, "server": top.Server, "stid": top.Stid,
			"type": top.Type, "result": top.Result, "wait_us": top.WaitUs, "service_us": top.ServiceUs, "total_us": top.TotalUs,
			"calls_inside": len(tree) - 1, "slowest_part": nil}
		if s := slowestOf(tree); s >= 0 {
			part := &tree[s]
			call["slowest_part"] = map[string]any{"id": part.ID, "depth": part.Depth, "client": part.Client, "server": part.Server, "type": part.Type,
				"own_us": part.OwnUs, "share": part.Share, "guess": part.Guess}
		}
		calls = append(calls, call)
		start = end
	}
	return map[string]any{"now_ms": now, "device": d.Name, "calls": calls,
		"reading": "The newest first. calls_inside: how many calls the server made while it held this one. slowest_part: where the most time went; " +
			"share is its part of this call's total_us, from 0 to 1. null: the call has no chain."}, nil
}

func toolCallChain(a *App, args toolArgs) (map[string]any, error) {
	now := a.now().UnixMilli()
	d, err := a.toolDevice(args.text["device"], now)
	if err != nil {
		return nil, err
	}
	tree, found, err := a.store.Chain(d.id, args.num["call"])
	if err != nil {
		return nil, err
	}
	if !found {
		return nil, toolError(fmt.Sprintf("The device %q has no stored call with the id %d. Call slow_calls first: it gives the ids of its calls.", d.Name, args.num["call"]))
	}
	slowest := slowestOf(tree)
	lines := []map[string]any{}
	for i := range tree {
		lines = append(lines, chainLine(&tree[i], i == slowest))
	}
	return map[string]any{"device": d.Name, "calls": len(tree), "lines": lines,
		"reading": "The top call first. depth 1 is a call the server of the line above made while it held that message, and so on. " +
			"own_us is total_us less the calls directly inside; share is own_us as a part of the top call's total_us. " + guessMeans}, nil
}

func toolBlockedNow(a *App, args toolArgs) (map[string]any, error) {
	now := a.now().UnixMilli()
	var devices []DeviceRow
	if name := args.text["device"]; name != "" {
		d, err := a.toolDevice(name, now)
		if err != nil {
			return nil, err
		}
		devices = []DeviceRow{d}
	} else {
		all, err := a.store.Devices(now, a.cfg, "")
		if err != nil {
			return nil, err
		}
		for _, d := range all { // the worst first, as list_devices: those with a deadlock lead
			if d.BlockedNow > 0 {
				devices = append(devices, d)
			}
		}
	}
	leftOut := max(0, len(devices)-blockedDevices)
	devices = devices[:len(devices)-leftOut]

	out, withDeadlock := []map[string]any{}, 0
	for _, d := range devices {
		open := []OpenRow{}
		if d.State != "offline" { // an offline device's blocked calls are old news, as on the page
			var err error
			if open, err = a.store.OpenNow(d.id); err != nil {
				return nil, err
			}
		}
		count := map[int64]int{}
		numbers := []int64{}
		for _, o := range open {
			if o.Deadlock > 0 {
				if count[o.Deadlock] == 0 {
					numbers = append(numbers, o.Deadlock)
				}
				count[o.Deadlock]++
			}
		}
		deadlocks := []map[string]any{}
		for _, n := range numbers {
			summary := fmt.Sprintf("%d calls can never end by themselves. %s", count[n], deadlockMeans)
			if count[n] == 1 {
				summary = "1 call can never end by itself. " + deadlockMeans
			}
			deadlocks = append(deadlocks, map[string]any{"number": n, "calls": count[n], "summary": summary})
		}
		if len(deadlocks) > 0 {
			withDeadlock++
		}
		out = append(out, map[string]any{"device": d.Name, "state": d.State, "blocked": open, "deadlocks": deadlocks})
	}
	return map[string]any{"now_ms": now, "devices": out, "devices_with_a_deadlock": withDeadlock, "devices_left_out": leftOut,
		"reading": "blocked: the calls that were blocked at the end of the device's newest batch; those of a deadlock first, in the order who waits on whom. " +
			"deadlock is the number of the deadlock a call is in, 0 for none. received false: no thread of the server has taken the message. " +
			"A device marks a deadlock only when every thread of every server in it was stuck for a second."}, nil
}

func toolFleetPairs(a *App, args toolArgs) (map[string]any, error) {
	now := a.now().UnixMilli()
	minutes := args.num["minutes"]
	pairs, err := a.store.FleetPairs(now - minutes*60*1000)
	if err != nil {
		return nil, err
	}
	return map[string]any{"now_ms": now, "minutes": minutes,
		"pairs": pairs[:min(len(pairs), int(args.num["limit"]))], "pairs_in_all": len(pairs)}, nil
}
