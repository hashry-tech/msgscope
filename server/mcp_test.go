package main

import (
	"bytes"
	"encoding/base64"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// POST /mcp: the address for AI assistants.
// The protocol is MCP, revision 2026-07-28, and the handshake of the 2025 revisions.

const mcpMeta = `"_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientInfo":{"name":"test","version":"1"},"io.modelcontextprotocol/clientCapabilities":{}}`

type mcpReply struct {
	Code   int
	Body   string
	Header http.Header
	Result map[string]any // the "result" of the answer, if it has one
	Error  map[string]any // its "error", if it has one
}

// One POST to /mcp with these headers.
func mcpSend(t *testing.T, app *App, body string, headers map[string]string) mcpReply {
	t.Helper()
	req := httptest.NewRequest(http.MethodPost, "/mcp", strings.NewReader(body))
	req.Header.Set("Content-Type", "application/json")
	req.Header.Set("Accept", "application/json, text/event-stream")
	for k, v := range headers {
		req.Header.Set(k, v)
	}
	rec := httptest.NewRecorder()
	app.routes().ServeHTTP(rec, req)
	out := mcpReply{Code: rec.Code, Body: rec.Body.String(), Header: rec.Header()}
	var answer map[string]any
	if rec.Body.Len() > 0 {
		if err := json.Unmarshal(rec.Body.Bytes(), &answer); err != nil {
			t.Fatalf("the answer is not JSON: %q", out.Body)
		}
		if ct := rec.Header().Get("Content-Type"); ct != "application/json" {
			t.Errorf("Content-Type %q, want application/json: never a stream", ct)
		}
	}
	out.Result, _ = answer["result"].(map[string]any)
	out.Error, _ = answer["error"].(map[string]any) // a JSON-RPC error is an object; the page's API says {"error":"text"}
	return out
}

// A request of revision 2026-07-28: the version and the capabilities in _meta, and the headers that mirror the body.
// extra is more of params, like `"name":"list_devices","arguments":{}`.
func mcpModern(t *testing.T, app *App, method, extra string) mcpReply {
	t.Helper()
	params := "{" + mcpMeta + "}"
	if extra != "" {
		params = "{" + extra + "," + mcpMeta + "}"
	}
	headers := map[string]string{"MCP-Protocol-Version": "2026-07-28", "Mcp-Method": method}
	if method == "tools/call" {
		var p struct{ Name string }
		json.Unmarshal([]byte(params), &p)
		headers["Mcp-Name"] = p.Name
	}
	return mcpSend(t, app, `{"jsonrpc":"2.0","id":7,"method":"`+method+`","params":`+params+`}`, headers)
}

// Calls a tool and gives its structured answer. isError says whether the tool refused.
func tool(t *testing.T, app *App, name, args string) (data map[string]any, text string, isError bool) {
	t.Helper()
	r := mcpModern(t, app, "tools/call", `"name":"`+name+`","arguments":`+args)
	if r.Code != 200 || r.Result == nil {
		t.Fatalf("tools/call %s %s: %d %s", name, args, r.Code, r.Body)
	}
	if r.Result["resultType"] != "complete" {
		t.Errorf("%s: resultType %v, want complete", name, r.Result["resultType"])
	}
	content, _ := r.Result["content"].([]any)
	if len(content) != 1 {
		t.Fatalf("%s: content %v, want one text block", name, r.Result["content"])
	}
	block, _ := content[0].(map[string]any)
	text, _ = block["text"].(string)
	if block["type"] != "text" || text == "" {
		t.Errorf("%s: content block %v", name, block)
	}
	isError, _ = r.Result["isError"].(bool)
	data, _ = r.Result["structuredContent"].(map[string]any)
	if !isError {
		// the text is the same JSON, for clients that read only text
		var fromText map[string]any
		if err := json.Unmarshal([]byte(text), &fromText); err != nil || data == nil {
			t.Fatalf("%s: text is not the JSON of structuredContent: %q", name, text)
		}
		a, _ := json.Marshal(data)
		b, _ := json.Marshal(fromText)
		if !bytes.Equal(a, b) {
			t.Errorf("%s: text and structuredContent differ", name)
		}
	}
	return data, text, isError
}

func list(m map[string]any, key string) []any {
	l, _ := m[key].([]any)
	return l
}

func obj(v any) map[string]any {
	m, _ := v.(map[string]any)
	return m
}

// A fleet for the tools: the recorded chain, the recorded deadlock, and a plain device.
func mcpFleet(t *testing.T) *App {
	t.Helper()
	app, _ := newApp(t)
	mustPost(t, app, testdata(t, "chain.ndjson"))    // replay-t15a
	mustPost(t, app, testdata(t, "deadlock.ndjson")) // replay-t15b
	mustPost(t, app, batchRows("car-1", "run-a", 1, sumLine("demo_client", "demo_server", "0x200", "ok", 100, 5_000_000, 51_000)))
	return app
}

// ---- the protocol, revision 2026-07-28

func TestMCPDiscover(t *testing.T) {
	app, _ := newApp(t)
	r := mcpModern(t, app, "server/discover", "")
	if r.Code != 200 || r.Result == nil {
		t.Fatalf("got %d %s", r.Code, r.Body)
	}
	if r.Result["resultType"] != "complete" || r.Result["cacheScope"] != "public" {
		t.Errorf("resultType %v, cacheScope %v", r.Result["resultType"], r.Result["cacheScope"])
	}
	if ttl, ok := r.Result["ttlMs"].(float64); !ok || ttl < 0 {
		t.Errorf("ttlMs %v, want a number of 0 or more", r.Result["ttlMs"])
	}
	if v := list(r.Result, "supportedVersions"); len(v) != 1 || v[0] != "2026-07-28" {
		t.Errorf("supportedVersions %v", v)
	}
	if caps := obj(r.Result["capabilities"]); caps["tools"] == nil || len(caps) != 1 {
		t.Errorf("capabilities %v, want tools and nothing else", caps)
	}
	info := obj(obj(r.Result["_meta"])["io.modelcontextprotocol/serverInfo"])
	if info["name"] != "msgscope-server" || info["version"] == nil {
		t.Errorf("serverInfo %v", info)
	}
	if s, _ := r.Result["instructions"].(string); !strings.Contains(s, "list_devices") || !strings.Contains(s, "read") {
		t.Errorf("instructions %q: they should say where to start and that nothing can be changed", s)
	}
	if !strings.Contains(r.Body, `"id":7`) || !strings.Contains(r.Body, `"jsonrpc":"2.0"`) {
		t.Errorf("the answer does not carry the request's id: %s", r.Body)
	}
	if r.Header.Get("Mcp-Session-Id") != "" {
		t.Error("a session id was made: this revision has none")
	}
}

func TestMCPToolsList(t *testing.T) {
	app, _ := newApp(t)
	r := mcpModern(t, app, "tools/list", "")
	if r.Code != 200 || r.Result["resultType"] != "complete" || r.Result["cacheScope"] != "public" || r.Result["ttlMs"] == nil {
		t.Fatalf("got %d %s", r.Code, r.Body)
	}
	names := []string{}
	for _, tl := range list(r.Result, "tools") {
		names = append(names, obj(tl)["name"].(string))
	}
	if got := strings.Join(names, " "); got != "list_devices device_overview slow_calls call_chain blocked_now fleet_pairs" {
		t.Errorf("tools: %s", got) // always in this order: a client may cache the list
	}
}

func TestMCPToolsCall(t *testing.T) {
	app := mcpFleet(t)
	data, text, isError := tool(t, app, "list_devices", "{}")
	if isError || len(list(data, "devices")) != 3 || !strings.Contains(text, `"car-1"`) {
		t.Errorf("list_devices: isError %v, %s", isError, text)
	}
}

func TestMCPHeaderMustAgree(t *testing.T) {
	app, _ := newApp(t)
	body := `{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"list_devices","arguments":{},` + mcpMeta + `}}`
	good := map[string]string{"MCP-Protocol-Version": "2026-07-28", "Mcp-Method": "tools/call", "Mcp-Name": "list_devices"}
	if r := mcpSend(t, app, body, good); r.Code != 200 {
		t.Fatalf("with every header right: %d %s", r.Code, r.Body)
	}
	for _, c := range []struct{ why, header, value string }{
		{"another method in the header", "Mcp-Method", "tools/list"},
		{"another tool in the header", "Mcp-Name", "fleet_pairs"},
		{"another version in the header", "MCP-Protocol-Version", "2025-11-25"},
		{"no method header", "Mcp-Method", ""},
		{"no name header", "Mcp-Name", ""},
		{"no version header", "MCP-Protocol-Version", ""},
	} {
		headers := map[string]string{}
		for k, v := range good {
			headers[k] = v
		}
		if c.value == "" {
			delete(headers, c.header)
		} else {
			headers[c.header] = c.value
		}
		r := mcpSend(t, app, body, headers)
		if r.Code != 400 || r.Error["code"] != float64(-32020) {
			t.Errorf("%s: got %d %s, want 400 with -32020", c.why, r.Code, r.Body)
		}
	}
}

func TestMCPNameHeaderMayBeBase64(t *testing.T) {
	app, _ := newApp(t)
	body := `{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"list_devices","arguments":{},` + mcpMeta + `}}`
	headers := map[string]string{"MCP-Protocol-Version": "2026-07-28", "Mcp-Method": "tools/call",
		"Mcp-Name": "=?base64?" + base64.StdEncoding.EncodeToString([]byte("list_devices")) + "?="}
	if r := mcpSend(t, app, body, headers); r.Code != 200 || r.Result == nil {
		t.Errorf("an encoded name that agrees: %d %s", r.Code, r.Body)
	}
	headers["Mcp-Name"] = "=?base64?" + base64.StdEncoding.EncodeToString([]byte("fleet_pairs")) + "?="
	if r := mcpSend(t, app, body, headers); r.Code != 400 || r.Error["code"] != float64(-32020) {
		t.Errorf("an encoded name that does not: %d %s", r.Code, r.Body)
	}
}

func TestMCPUnknownVersion(t *testing.T) { // edge case: an assistant sends a version the server does not speak
	app, _ := newApp(t)
	body := `{"jsonrpc":"2.0","id":3,"method":"tools/list","params":{"_meta":{"io.modelcontextprotocol/protocolVersion":"2027-01-01","io.modelcontextprotocol/clientCapabilities":{}}}}`
	r := mcpSend(t, app, body, map[string]string{"MCP-Protocol-Version": "2027-01-01", "Mcp-Method": "tools/list"})
	if r.Code != 400 || r.Error["code"] != float64(-32022) {
		t.Fatalf("got %d %s, want 400 with -32022", r.Code, r.Body)
	}
	data := obj(r.Error["data"])
	if v := list(data, "supported"); len(v) != 1 || v[0] != "2026-07-28" || data["requested"] != "2027-01-01" {
		t.Errorf("error data %v: it must list what the server speaks, and what was asked", data)
	}
}

func TestMCPNoClientCapabilitiesIs400(t *testing.T) { // the spec: a request missing a required _meta field is malformed
	app, _ := newApp(t)
	body := `{"jsonrpc":"2.0","id":3,"method":"tools/list","params":{"_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28"}}}`
	r := mcpSend(t, app, body, map[string]string{"MCP-Protocol-Version": "2026-07-28", "Mcp-Method": "tools/list"})
	if r.Code != 400 || r.Error["code"] != float64(-32602) {
		t.Errorf("no clientCapabilities: got %d %s, want 400 with -32602", r.Code, r.Body)
	}
	// the header says this revision, the body says nothing: the version is the missing field
	body = `{"jsonrpc":"2.0","id":3,"method":"tools/list","params":{}}`
	r = mcpSend(t, app, body, map[string]string{"MCP-Protocol-Version": "2026-07-28", "Mcp-Method": "tools/list"})
	if r.Code != 400 || r.Error["code"] != float64(-32602) {
		t.Errorf("no version in the body: got %d %s, want 400 with -32602", r.Code, r.Body)
	}
}

func TestMCPUnknownMethod(t *testing.T) {
	app, _ := newApp(t)
	for _, method := range []string{"resources/list", "prompts/list", "subscriptions/listen", "no/such"} {
		r := mcpModern(t, app, method, "")
		if r.Code != 404 || r.Error["code"] != float64(-32601) { // 404 with a JSON-RPC body: how a client tells it from a server with no /mcp
			t.Errorf("%s: got %d %s, want 404 with -32601", method, r.Code, r.Body)
		}
	}
}

func TestMCPUnknownTool(t *testing.T) {
	app, _ := newApp(t)
	r := mcpModern(t, app, "tools/call", `"name":"delete_everything","arguments":{}`)
	if r.Error["code"] != float64(-32602) || !strings.Contains(r.Body, "delete_everything") {
		t.Errorf("an unknown tool: got %d %s, want -32602 that names it", r.Code, r.Body)
	}
	body := `{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"arguments":{},` + mcpMeta + `}}` // a call with no name
	if r = mcpSend(t, app, body, map[string]string{"MCP-Protocol-Version": "2026-07-28", "Mcp-Method": "tools/call", "Mcp-Name": ""}); r.Error["code"] != float64(-32602) && r.Error["code"] != float64(-32020) {
		t.Errorf("a call with no name: got %d %s", r.Code, r.Body)
	}
	r = mcpModern(t, app, "tools/call", `"name":"list_devices","arguments":[1,2]`) // arguments that are not an object
	if r.Error["code"] != float64(-32602) {
		t.Errorf("arguments that are a list: got %d %s, want -32602", r.Code, r.Body)
	}
}

func TestMCPBadJSON(t *testing.T) {
	app, _ := newApp(t)
	for body, code := range map[string]float64{
		`this is not JSON`:                          -32700,
		`{"jsonrpc":"2.0","id":1,"method":`:         -32700,
		`"just a string"`:                           -32600,
		`{"jsonrpc":"1.0","id":1,"method":"ping"}`:  -32600,
		`{"jsonrpc":"2.0","id":1}`:                  -32600,
		`{"jsonrpc":"2.0","id":1,"method":17}`:      -32600,
		`{"jsonrpc":"2.0","id":{"a":1},"method":1}`: -32600,
	} {
		r := mcpSend(t, app, body, nil)
		if r.Code != 400 || r.Error["code"] != code {
			t.Errorf("%s: got %d %s, want 400 with %v", body, r.Code, r.Body, code)
		}
	}
}

func TestMCPBatchIsRefused(t *testing.T) {
	app, _ := newApp(t)
	r := mcpSend(t, app, `[{"jsonrpc":"2.0","id":1,"method":"ping"},{"jsonrpc":"2.0","id":2,"method":"ping"}]`, nil)
	if r.Code != 400 || r.Error["code"] != float64(-32600) {
		t.Errorf("got %d %s, want 400 with -32600: one message per POST", r.Code, r.Body)
	}
}

func TestMCPNotificationGets202(t *testing.T) {
	app, _ := newApp(t)
	body := `{"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":1,` + mcpMeta + `}}`
	r := mcpSend(t, app, body, map[string]string{"MCP-Protocol-Version": "2026-07-28", "Mcp-Method": "notifications/cancelled"})
	if r.Code != 202 || r.Body != "" {
		t.Errorf("got %d %q, want 202 with no body", r.Code, r.Body)
	}
}

func TestMCPGetIs405(t *testing.T) {
	app, _ := newApp(t)
	for _, method := range []string{http.MethodGet, http.MethodDelete, http.MethodPut} {
		rec := httptest.NewRecorder()
		app.routes().ServeHTTP(rec, httptest.NewRequest(method, "/mcp", nil))
		if rec.Code != 405 || rec.Header().Get("Allow") != "POST" {
			t.Errorf("%s /mcp: %d, Allow %q, want 405 and POST", method, rec.Code, rec.Header().Get("Allow"))
		}
		if strings.Contains(rec.Header().Get("Content-Type"), "event-stream") {
			t.Errorf("%s /mcp opened a stream", method)
		}
	}
}

func TestMCPBodyTooBig(t *testing.T) {
	app, _ := newApp(t)
	big := `{"jsonrpc":"2.0","id":1,"method":"tools/list","params":{"pad":"` + strings.Repeat("x", 70_000) + `",` + mcpMeta + `}}`
	r := mcpSend(t, app, big, map[string]string{"MCP-Protocol-Version": "2026-07-28", "Mcp-Method": "tools/list"})
	if r.Code != http.StatusRequestEntityTooLarge {
		t.Errorf("a body of 70 KB: got %d, want 413", r.Code)
	}
}

// ---- the six tools

func TestToolListDevices(t *testing.T) {
	app := mcpFleet(t)
	data, _, _ := tool(t, app, "list_devices", "{}")
	devices := list(data, "devices")
	if len(devices) != 3 || data["now_ms"] == nil {
		t.Fatalf("got %v", data)
	}
	first := obj(devices[0]) // the one with the deadlock comes first, as on the page
	if first["name"] != "replay-t15b" || first["deadlocked"] != float64(3) || first["blocked_now"] != float64(3) || first["state"] != "online" {
		t.Errorf("first device: %v", first)
	}
	for _, key := range []string{"calls_per_s", "failed_share", "worst_us", "oldest_blocked_us", "last_seen_ms"} { // times say their unit
		if _, ok := first[key]; !ok {
			t.Errorf("a device has no %s", key)
		}
	}
}

func TestToolDeviceOverview(t *testing.T) {
	app := mcpFleet(t)
	data, _, isError := tool(t, app, "device_overview", `{"device":"replay-t15a"}`)
	if isError || obj(data["device"])["name"] != "replay-t15a" || data["minutes"] != float64(15) {
		t.Fatalf("got %v", data)
	}
	pairs := list(data, "pairs")
	if len(pairs) != 20 || data["pairs_in_all"].(float64) < 20 { // its 20 slowest pairs
		t.Fatalf("%d pairs of %v", len(pairs), data["pairs_in_all"])
	}
	if p := obj(pairs[0]); p["client"] != "demo_client" || p["server"] != "demo_relay" || p["max_us"].(float64) < 60_000 {
		t.Errorf("the slowest pair: %v", p)
	}
	data, _, _ = tool(t, app, "device_overview", `{"device":"replay-t15a","minutes":60}`)
	if data["minutes"] != float64(60) {
		t.Errorf("minutes: %v", data["minutes"])
	}
	if _, text, isError := tool(t, app, "device_overview", `{"device":"replay-t15a","minutes":0}`); !isError || !strings.Contains(text, "minutes") {
		t.Errorf("minutes 0: isError %v, %q", isError, text)
	}
	if _, text, isError := tool(t, app, "device_overview", `{}`); !isError || !strings.Contains(text, "device") {
		t.Errorf("no device: isError %v, %q", isError, text)
	}
	if _, text, isError := tool(t, app, "device_overview", `{"device":"replay-t15a","colour":"red"}`); !isError || !strings.Contains(text, "colour") {
		t.Errorf("an argument the tool does not have: isError %v, %q", isError, text)
	}
}

func TestToolSlowCalls(t *testing.T) {
	app := mcpFleet(t)
	data, _, isError := tool(t, app, "slow_calls", `{"device":"replay-t15a"}`)
	calls := list(data, "calls")
	if isError || len(calls) != 6 { // five calls through the relay and one of the tracer: top calls only
		t.Fatalf("isError %v, %d calls: %v", isError, len(calls), data)
	}
	demo := 0
	for _, c := range calls {
		call := obj(c)
		if call["client"] != "demo_client" {
			continue
		}
		demo++
		part := obj(call["slowest_part"]) // where the time went: the relay's call to the server
		if call["calls_inside"] != float64(1) || part["client"] != "demo_relay" || part["server"] != "demo_server" || part["share"].(float64) < 0.8 {
			t.Errorf("a call through the relay: %v", call)
		}
		if call["id"] == nil || call["total_us"].(float64) < 60_000 {
			t.Errorf("a call through the relay: %v", call)
		}
	}
	if demo != 5 {
		t.Errorf("%d calls of the demo client, want 5", demo)
	}
	data, _, _ = tool(t, app, "slow_calls", `{"device":"replay-t15a","limit":2}`)
	if len(list(data, "calls")) != 2 {
		t.Errorf("limit 2: %d calls", len(list(data, "calls")))
	}
	if _, text, isError := tool(t, app, "slow_calls", `{"device":"replay-t15a","limit":51}`); !isError || !strings.Contains(text, "50") {
		t.Errorf("limit 51: isError %v, %q", isError, text)
	}
}

func TestToolCallChain(t *testing.T) {
	app := mcpFleet(t)
	data, _, _ := tool(t, app, "slow_calls", `{"device":"replay-t15a","limit":50}`)
	var id float64
	for _, c := range list(data, "calls") {
		if obj(c)["client"] == "demo_client" {
			id = obj(c)["id"].(float64)
			break
		}
	}
	args, _ := json.Marshal(map[string]any{"device": "replay-t15a", "call": id})
	data, _, isError := tool(t, app, "call_chain", string(args))
	lines := list(data, "lines")
	if isError || len(lines) != 2 {
		t.Fatalf("isError %v, lines %v", isError, lines)
	}
	top, in := obj(lines[0]), obj(lines[1])
	if top["depth"] != float64(0) || top["client"] != "demo_client" || in["depth"] != float64(1) || in["server"] != "demo_server" || in["guess"] != false {
		t.Errorf("the tree: %v then %v", top, in)
	}
	if top["own_us"].(float64) > 12_000 || in["share"].(float64) < 0.8 || in["slowest_part"] != true || top["slowest_part"] != false {
		t.Errorf("own time and share: %v then %v", top, in)
	}
	// the id of the call inside gives the same tree
	args, _ = json.Marshal(map[string]any{"device": "replay-t15a", "call": in["id"]})
	if again, _, _ := tool(t, app, "call_chain", string(args)); len(list(again, "lines")) != 2 {
		t.Errorf("by the inner call's id: %v", again)
	}
	if _, text, isError := tool(t, app, "call_chain", `{"device":"replay-t15a","call":987654}`); !isError || !strings.Contains(text, "slow_calls") {
		t.Errorf("an id that is not there: isError %v, %q", isError, text)
	}
}

func TestToolBlockedNowWithADeadlock(t *testing.T) {
	app := mcpFleet(t)
	data, text, isError := tool(t, app, "blocked_now", `{"device":"replay-t15b"}`)
	devices := list(data, "devices")
	if isError || len(devices) != 1 {
		t.Fatalf("isError %v: %s", isError, text)
	}
	d := obj(devices[0])
	blocked, deadlocks := list(d, "blocked"), list(d, "deadlocks")
	if d["device"] != "replay-t15b" || len(blocked) != 3 || len(deadlocks) != 1 {
		t.Fatalf("got %v", d)
	}
	dl := obj(deadlocks[0])
	if dl["calls"] != float64(3) || !strings.Contains(dl["summary"].(string), "can never end by themselves") {
		t.Errorf("the deadlock: %v", dl)
	}
	if b := obj(blocked[2]); b["client"] != "demo_server" || b["server"] != "demo_relay" || b["received"] != false || b["deadlock"] != float64(1) || b["age_us"] == nil {
		t.Errorf("the call nobody took: %v", b)
	}

	data, _, _ = tool(t, app, "blocked_now", `{}`) // every device: only those with a blocked call
	if devices = list(data, "devices"); len(devices) != 1 || obj(devices[0])["device"] != "replay-t15b" {
		t.Errorf("all devices: %v", data)
	}
	if data["devices_with_a_deadlock"] != float64(1) {
		t.Errorf("devices_with_a_deadlock: %v", data["devices_with_a_deadlock"])
	}
}

func TestToolFleetPairs(t *testing.T) {
	app := mcpFleet(t)
	data, _, isError := tool(t, app, "fleet_pairs", `{}`)
	pairs := list(data, "pairs")
	if isError || len(pairs) != 20 || data["minutes"] != float64(15) {
		t.Fatalf("isError %v, %d pairs, minutes %v", isError, len(pairs), data["minutes"])
	}
	if p := obj(pairs[0]); p["devices"] == nil || p["n"] == nil || p["max_us"] == nil || p["avg_us"] == nil || p["failed"] == nil {
		t.Errorf("a pair: %v", p)
	}
	data, _, _ = tool(t, app, "fleet_pairs", `{"minutes":5,"limit":3}`)
	if len(list(data, "pairs")) != 3 || data["minutes"] != float64(5) {
		t.Errorf("limit 3: %v", data)
	}
}

func TestToolUnknownDeviceIsAnError(t *testing.T) { // edge case: an assistant asks for a device that does not exist
	app := mcpFleet(t)
	for _, c := range []struct{ name, args string }{
		{"device_overview", `{"device":"car-99"}`}, {"slow_calls", `{"device":"car-99"}`},
		{"call_chain", `{"device":"car-99","call":1}`}, {"blocked_now", `{"device":"car-99"}`},
	} {
		_, text, isError := tool(t, app, c.name, c.args)
		if !isError || !strings.Contains(text, "car-99") || !strings.Contains(text, "list_devices") {
			t.Errorf("%s: isError %v, %q: it should say to call list_devices first", c.name, isError, text)
		}
	}
}

func TestToolSchemasAreValid(t *testing.T) {
	app, _ := newApp(t)
	r := mcpModern(t, app, "tools/list", "")
	for _, tl := range list(r.Result, "tools") {
		def := obj(tl)
		name, _ := def["name"].(string)
		if d, _ := def["description"].(string); len(d) < 40 {
			t.Errorf("%s: its description is too short to choose it by: %q", name, d)
		}
		schema := obj(def["inputSchema"])
		if schema["type"] != "object" || schema["additionalProperties"] != false {
			t.Errorf("%s: inputSchema %v", name, schema)
		}
		props := obj(schema["properties"])
		for _, req := range list(schema, "required") {
			if props[req.(string)] == nil {
				t.Errorf("%s: %v is required and not described", name, req)
			}
		}
		for p, s := range props {
			if kind := obj(s)["type"]; kind != "string" && kind != "integer" {
				t.Errorf("%s.%s: type %v", name, p, kind)
			}
			if d, _ := obj(s)["description"].(string); d == "" {
				t.Errorf("%s.%s has no description", name, p)
			}
		}
		if obj(def["annotations"])["readOnlyHint"] != true {
			t.Errorf("%s: not marked read-only", name)
		}
	}
}

func TestToolsNeverWrite(t *testing.T) { // an assistant can change nothing
	path := filepath.Join(t.TempDir(), "test.db")
	app, _ := openApp(t, path)
	mustPost(t, app, testdata(t, "chain.ndjson"))
	mustPost(t, app, testdata(t, "deadlock.ndjson"))
	id := count(t, app, `SELECT min(rowid) FROM calls`)
	if _, err := app.store.checkpoint(); err != nil {
		t.Fatal(err)
	}
	before, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	rows := count(t, app, `SELECT (SELECT count(*) FROM calls) + (SELECT count(*) FROM open_now) + (SELECT count(*) FROM sums) + (SELECT count(*) FROM runs)`)

	idArg, _ := json.Marshal(id)
	for name, args := range map[string]string{
		"list_devices": `{}`, "device_overview": `{"device":"replay-t15a"}`, "slow_calls": `{"device":"replay-t15a"}`,
		"call_chain": `{"device":"replay-t15a","call":` + string(idArg) + `}`, "blocked_now": `{}`, "fleet_pairs": `{}`,
	} {
		if _, text, isError := tool(t, app, name, args); isError {
			t.Errorf("%s: %s", name, text)
		}
	}
	mcpModern(t, app, "tools/list", "")
	mcpModern(t, app, "server/discover", "")

	if _, err := app.store.checkpoint(); err != nil {
		t.Fatal(err)
	}
	after, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(before, after) {
		t.Error("the data file changed while the tools were called")
	}
	if n := count(t, app, `SELECT (SELECT count(*) FROM calls) + (SELECT count(*) FROM open_now) + (SELECT count(*) FROM sums) + (SELECT count(*) FROM runs)`); n != rows {
		t.Errorf("rows: %d before, %d after", rows, n)
	}
}

// ---- the route and the switch

func TestMCPIsRouted(t *testing.T) {
	app, _ := newApp(t)
	if r := mcpModern(t, app, "tools/list", ""); r.Code != 200 {
		t.Errorf("POST /mcp: %d", r.Code)
	}
	rec := httptest.NewRecorder() // the page's own addresses are where they were
	app.routes().ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/api/devices", nil))
	if rec.Code != 200 {
		t.Errorf("GET /api/devices: %d", rec.Code)
	}
}

func TestNoMCPFlagAnswers404(t *testing.T) { // edge case: the server was started with --no-mcp
	app, _ := newApp(t)
	app.cfg.NoMCP = true
	r := mcpModern(t, app, "tools/list", "")
	if r.Code != 404 || r.Result != nil {
		t.Errorf("POST /mcp with --no-mcp: %d %s, want 404", r.Code, r.Body)
	}
	if r.Error != nil && r.Error["code"] != nil { // not a JSON-RPC error: nothing here speaks MCP
		t.Errorf("the 404 looks like an MCP answer: %s", r.Body)
	}
	rec := httptest.NewRecorder()
	app.routes().ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/api/devices", nil))
	if rec.Code != 200 {
		t.Errorf("GET /api/devices with --no-mcp: %d", rec.Code)
	}
}

func TestFlagNoMCP(t *testing.T) {
	cfg, err := parseFlags(nil)
	if err != nil || cfg.NoMCP {
		t.Errorf("no flag: NoMCP %v (%v), want /mcp on", cfg.NoMCP, err)
	}
	cfg, err = parseFlags([]string{"--no-mcp"})
	if err != nil || !cfg.NoMCP {
		t.Errorf("--no-mcp: NoMCP %v (%v)", cfg.NoMCP, err)
	}
}

func TestUsageNamesEveryFlag(t *testing.T) {
	for _, flag := range []string{"--listen", "--data", "--keep-summaries", "--keep-calls", "--late-after", "--offline-after", "--no-mcp"} {
		if !strings.Contains(usage, flag) {
			t.Errorf("the usage text does not name %s", flag)
		}
	}
	if !strings.Contains(usage, "/mcp") || !strings.Contains(usage, "read") {
		t.Error("the usage text does not say what /mcp is")
	}
}

// ---- a web page in a browser must not read the data through /mcp

func mcpWithOrigin(t *testing.T, app *App, host, origin string) mcpReply {
	t.Helper()
	req := httptest.NewRequest(http.MethodPost, "/mcp", strings.NewReader(`{"jsonrpc":"2.0","id":1,"method":"tools/list","params":{`+mcpMeta+`}}`))
	req.Host = host
	req.Header.Set("MCP-Protocol-Version", "2026-07-28")
	req.Header.Set("Mcp-Method", "tools/list")
	if origin != "" {
		req.Header.Set("Origin", origin)
	}
	rec := httptest.NewRecorder()
	app.routes().ServeHTTP(rec, req)
	return mcpReply{Code: rec.Code, Body: rec.Body.String()}
}

func TestMCPForeignOriginIs403(t *testing.T) { // edge case: a web page in a browser posts to /mcp
	app, _ := newApp(t)
	for _, origin := range []string{"https://evil.example", "http://fleet.example.evil.com", "null", "http://192.168.1.10:9999.evil.example",
		"http://192.168.1.10:9999", "http://192.168.1.11:8080"} {
		if r := mcpWithOrigin(t, app, "192.168.1.10:8080", origin); r.Code != 403 {
			t.Errorf("Origin %s: got %d, want 403", origin, r.Code)
		}
	}
	// A name is refused even when it is the name the request was sent to. That is what a DNS
	// rebinding attack looks like: a page on a name its owner has pointed at this server.
	if r := mcpWithOrigin(t, app, "fleet.evil.example:8080", "http://fleet.evil.example:8080"); r.Code != 403 {
		t.Errorf("an Origin with a name, the same as Host: got %d, want 403", r.Code)
	}
}

func TestMCPSameOriginPasses(t *testing.T) {
	app, _ := newApp(t)
	for host, origin := range map[string]string{
		"192.168.1.10:8080": "http://192.168.1.10:8080", // a page loaded from this server by its number
		"[fd00::10]:8080":   "http://[fd00::10]:8080",
		"10.0.0.5:8080":     "http://localhost:5173", // a tool on the user's own machine
		"10.0.0.6:8080":     "http://127.0.0.1:6274",
		"10.0.0.7:8080":     "http://[::1]:3000",
	} {
		if r := mcpWithOrigin(t, app, host, origin); r.Code != 200 {
			t.Errorf("Host %s, Origin %s: got %d, want 200", host, origin, r.Code)
		}
	}
}

func TestMCPNoOriginPasses(t *testing.T) { // an assistant, or curl
	app, _ := newApp(t)
	if r := mcpWithOrigin(t, app, "192.168.1.10:8080", ""); r.Code != 200 {
		t.Errorf("no Origin header: got %d, want 200", r.Code)
	}
}

// ---- the handshake of the 2025 revisions

func mcpOlder(t *testing.T, app *App, body, version string) mcpReply {
	t.Helper()
	headers := map[string]string{}
	if version != "" {
		headers["MCP-Protocol-Version"] = version
	}
	return mcpSend(t, app, body, headers)
}

func initBody(version string) string {
	return `{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"` + version + `","capabilities":{},"clientInfo":{"name":"older","version":"1"}}}`
}

func TestMCPInitializeOlderVersions(t *testing.T) { // edge case: an assistant from 2025 starts with initialize
	app, _ := newApp(t)
	for _, v := range []string{"2025-11-25", "2025-06-18", "2025-03-26"} {
		r := mcpOlder(t, app, initBody(v), "")
		if r.Code != 200 || r.Result["protocolVersion"] != v {
			t.Errorf("initialize with %s: %d %s", v, r.Code, r.Body)
			continue
		}
		info := obj(r.Result["serverInfo"])
		if obj(r.Result["capabilities"])["tools"] == nil || info["name"] != "msgscope-server" || info["version"] == nil || r.Result["instructions"] == nil {
			t.Errorf("initialize with %s: %s", v, r.Body)
		}
		if r.Result["resultType"] != nil {
			t.Errorf("initialize with %s: an older answer has no resultType", v)
		}
		if r.Header.Get("Mcp-Session-Id") != "" {
			t.Error("a session id was made: the server keeps no session")
		}
	}
}

func TestMCPInitializeUnknownVersionGetsOurs(t *testing.T) {
	app, _ := newApp(t)
	for _, v := range []string{"2024-11-05", "2030-01-01", ""} {
		r := mcpOlder(t, app, initBody(v), "")
		if r.Code != 200 || r.Result["protocolVersion"] != "2025-11-25" { // the newest of the older ones: the client decides if it can speak it
			t.Errorf("initialize with %q: %d %s", v, r.Code, r.Body)
		}
	}
}

func TestMCPInitializedGets202(t *testing.T) {
	app, _ := newApp(t)
	r := mcpOlder(t, app, `{"jsonrpc":"2.0","method":"notifications/initialized"}`, "2025-11-25")
	if r.Code != 202 || r.Body != "" {
		t.Errorf("got %d %q, want 202 with no body", r.Code, r.Body)
	}
}

func TestMCPPing(t *testing.T) {
	app, _ := newApp(t)
	r := mcpOlder(t, app, `{"jsonrpc":"2.0","id":"p1","method":"ping"}`, "2025-06-18")
	if r.Code != 200 || r.Result == nil || len(r.Result) != 0 || !strings.Contains(r.Body, `"id":"p1"`) {
		t.Errorf("got %d %s, want an empty result with the request's id", r.Code, r.Body)
	}
}

func TestMCPOlderToolsCallHasNoResultType(t *testing.T) {
	app := mcpFleet(t)
	r := mcpOlder(t, app, `{"jsonrpc":"2.0","id":2,"method":"tools/list"}`, "2025-11-25")
	if r.Code != 200 || len(list(r.Result, "tools")) != 6 || r.Result["resultType"] != nil || r.Result["ttlMs"] != nil {
		t.Errorf("tools/list: %d %s", r.Code, r.Body)
	}
	r = mcpOlder(t, app, `{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"list_devices","arguments":{}}}`, "2025-11-25")
	if r.Code != 200 || r.Result["resultType"] != nil || r.Result["isError"] != false || len(list(obj(r.Result["structuredContent"]), "devices")) != 3 {
		t.Errorf("tools/call: %d %s", r.Code, r.Body)
	}
	// a call with no arguments at all, as some clients send for a tool that takes none
	r = mcpOlder(t, app, `{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"list_devices"}}`, "2025-11-25")
	if r.Code != 200 || r.Result["isError"] != false {
		t.Errorf("tools/call with no arguments: %d %s", r.Code, r.Body)
	}
	// an unknown method is an error in the answer, with HTTP 200, as that form expects
	r = mcpOlder(t, app, `{"jsonrpc":"2.0","id":5,"method":"resources/list"}`, "2025-11-25")
	if r.Code != 200 || r.Error["code"] != float64(-32601) {
		t.Errorf("an unknown method: %d %s, want 200 with -32601", r.Code, r.Body)
	}
	// a header that names a version nobody speaks
	r = mcpOlder(t, app, `{"jsonrpc":"2.0","id":6,"method":"tools/list"}`, "2019-01-01")
	if r.Code != 400 {
		t.Errorf("an unknown version in the header: %d, want 400", r.Code)
	}
}

func TestMCPToolsCallWithoutInitialize(t *testing.T) { // the server keeps no state: every request stands alone
	app := mcpFleet(t)
	r := mcpOlder(t, app, `{"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"fleet_pairs","arguments":{"limit":1}}}`, "")
	if r.Code != 200 || len(list(obj(r.Result["structuredContent"]), "pairs")) != 1 {
		t.Errorf("got %d %s", r.Code, r.Body)
	}
	req := httptest.NewRequest(http.MethodPost, "/mcp", strings.NewReader(`{"jsonrpc":"2.0","id":9,"method":"tools/list"}`))
	req.Header.Set("Mcp-Session-Id", "a-session-this-server-never-made") // one that is received is ignored
	rec := httptest.NewRecorder()
	app.routes().ServeHTTP(rec, req)
	if rec.Code != 200 || rec.Header().Get("Mcp-Session-Id") != "" {
		t.Errorf("with a session id: %d, answered with session %q", rec.Code, rec.Header().Get("Mcp-Session-Id"))
	}
}
