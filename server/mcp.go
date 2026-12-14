package main

import (
	"encoding/base64"
	"encoding/json"
	"errors"
	"io"
	"log"
	"net"
	"net/http"
	"net/url"
	"slices"
	"strings"
)

// POST /mcp: the address for AI assistants.
//
// It speaks MCP, the Model Context Protocol, over plain HTTP: one JSON-RPC 2.0
// message per POST, one JSON object back. Never a stream. An assistant that is
// given this address can list the tools below and call them. Every tool only
// reads: nothing here can change the data, start a tail or change a setting.
//
// Two forms of the protocol are answered, each request by itself. The server
// keeps no session and no state between requests.
//
//   - Revision 2026-07-28. Every request names its version and the client's
//     capabilities in params._meta, and mirrors version, method and tool name
//     in headers. Methods: server/discover, tools/list, tools/call.
//   - The revisions of 2025 (2025-11-25, 2025-06-18, 2025-03-26), which start
//     with a handshake: initialize, notifications/initialized, then tools/list
//     and tools/call, and ping. A request with no version in _meta is taken as
//     this form.
//
// There is no login, as for the page: who can reach the port can use the
// tools. `--no-mcp` turns the address off.

const (
	mcpVersion    = "2026-07-28"
	mcpMaxBody    = 64 << 10
	mcpListTTLMs  = 60 * 60 * 1000 // the tools are the same until the server is built anew
	serverName    = "msgscope-server"
	serverVersion = "1.1.0"

	metaVersion = "io.modelcontextprotocol/protocolVersion"
	metaClient  = "io.modelcontextprotocol/clientCapabilities"
	metaServer  = "io.modelcontextprotocol/serverInfo"
)

// The older revisions the handshake is answered for, the newest first.
var mcpOlderVersions = []string{"2025-11-25", "2025-06-18", "2025-03-26"}

const mcpInstructions = "This server holds what QNX devices that run msgscope reported about their message passing: " +
	"who called whom, how long each call took, and which calls are blocked right now. Everything here is read-only. " +
	"Start with list_devices. For a slow device call slow_calls, then call_chain with a call's id to see which server used the time. " +
	"blocked_now shows blocked calls and deadlocks. fleet_pairs adds up all devices. " +
	"Times are in microseconds where a key ends in _us, and in milliseconds since 1970 where it ends in _ms."

// JSON-RPC error codes: the standard ones, and those the MCP spec defines.
const (
	rpcParseError     = -32700
	rpcInvalidRequest = -32600
	rpcNoSuchMethod   = -32601
	rpcInvalidParams  = -32602
	rpcInternal       = -32603
	mcpHeaderMismatch = -32020
	mcpBadVersion     = -32022
)

type rpcError struct {
	Code    int    `json:"code"`
	Message string `json:"message"`
	Data    any    `json:"data,omitempty"`
}

// mcpAnswer writes one JSON-RPC response: a result, or an error.
func mcpAnswer(w http.ResponseWriter, status int, id json.RawMessage, result any, e *rpcError) {
	if len(id) == 0 {
		id = json.RawMessage("null") // an error for a message whose id could not be read
	}
	body := struct {
		JSONRPC string          `json:"jsonrpc"`
		ID      json.RawMessage `json:"id"`
		Result  any             `json:"result,omitempty"`
		Error   *rpcError       `json:"error,omitempty"`
	}{"2.0", id, result, e}
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(status)
	json.NewEncoder(w).Encode(body)
}

func mcpRefuse(w http.ResponseWriter, status int, id json.RawMessage, code int, message string, data any) {
	mcpAnswer(w, status, id, nil, &rpcError{Code: code, Message: message, Data: data})
}

// originAllowed: may a request with this Origin header use /mcp?
//
// An assistant, or curl, sends no Origin: that passes. A browser sends one
// with every POST a page makes. Only two kinds pass: a page on the user's own
// machine (localhost), for local tools; and a page loaded from this server by
// its number, not by a name. A name is refused even when it is the name the
// request was sent to: that is what a DNS rebinding attack looks like, a page
// on a name the attacker owns that now points at this server.
func originAllowed(r *http.Request) bool {
	origin := r.Header.Get("Origin")
	if origin == "" {
		return true
	}
	u, err := url.Parse(origin)
	if err != nil || u.Host == "" {
		return false
	}
	host := u.Hostname()
	if host == "localhost" || host == "127.0.0.1" || host == "::1" {
		return true
	}
	return net.ParseIP(host) != nil && strings.EqualFold(u.Host, r.Host)
}

// A tool's name as the Mcp-Name header carries it: plain, or "=?base64?...?=" for a
// name that is not plain ASCII.
func decodeHeaderValue(v string) string {
	if rest, ok := strings.CutPrefix(v, "=?base64?"); ok && strings.HasSuffix(rest, "?=") {
		if raw, err := base64.StdEncoding.DecodeString(strings.TrimSuffix(rest, "?=")); err == nil {
			return string(raw)
		}
	}
	return v
}

func (a *App) handleNoMCP(w http.ResponseWriter, r *http.Request) {
	apiError(w, http.StatusNotFound, "there is nothing at this address")
}

func (a *App) handleMCP(w http.ResponseWriter, r *http.Request) {
	if !originAllowed(r) {
		mcpRefuse(w, http.StatusForbidden, nil, rpcInvalidRequest, "this address is not for web pages: the Origin header names another site", nil)
		return
	}
	if r.Method != http.MethodPost {
		// No stream to open with GET and no session to end with DELETE.
		w.Header().Set("Allow", http.MethodPost)
		mcpRefuse(w, http.StatusMethodNotAllowed, nil, rpcInvalidRequest, "send one JSON-RPC message with POST", nil)
		return
	}
	body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, mcpMaxBody))
	if err != nil {
		var tooBig *http.MaxBytesError
		if errors.As(err, &tooBig) {
			mcpRefuse(w, http.StatusRequestEntityTooLarge, nil, rpcInvalidRequest, "the message is over 64 KB", nil)
		} else {
			mcpRefuse(w, http.StatusBadRequest, nil, rpcParseError, "the message could not be read to its end", nil)
		}
		return
	}

	// One JSON-RPC message: an object with "jsonrpc":"2.0", a method, and an id unless it is a notification.
	if !json.Valid(body) {
		mcpRefuse(w, http.StatusBadRequest, nil, rpcParseError, "the body is not JSON", nil)
		return
	}
	var req struct {
		JSONRPC string                     `json:"jsonrpc"`
		ID      json.RawMessage            `json:"id"`
		Method  *string                    `json:"method"`
		Params  map[string]json.RawMessage `json:"params"`
	}
	if err := json.Unmarshal(body, &req); err != nil || req.JSONRPC != "2.0" || req.Method == nil {
		mcpRefuse(w, http.StatusBadRequest, nil, rpcInvalidRequest, `send one JSON-RPC 2.0 request: an object with "jsonrpc":"2.0", "method" and "id". Not a list.`, nil)
		return
	}
	if len(req.ID) > 0 && req.ID[0] != '"' && req.ID[0] != '-' && (req.ID[0] < '0' || req.ID[0] > '9') {
		mcpRefuse(w, http.StatusBadRequest, nil, rpcInvalidRequest, "the id must be a string or a number", nil)
		return
	}
	id, method := req.ID, *req.Method

	// Which form of the protocol? The body says: the newer form names its version in _meta.
	var meta map[string]json.RawMessage
	if raw, ok := req.Params["_meta"]; ok {
		json.Unmarshal(raw, &meta) // not an object: stays empty
	}
	var asked string
	json.Unmarshal(meta[metaVersion], &asked)
	header := r.Header.Get("MCP-Protocol-Version")
	modern := asked != ""

	if !modern {
		if header == mcpVersion {
			mcpRefuse(w, http.StatusBadRequest, id, rpcInvalidParams, "params._meta has no "+metaVersion+": revision "+mcpVersion+" needs it on every request", nil)
			return
		}
		if header != "" && !slices.Contains(mcpOlderVersions, header) {
			mcpRefuse(w, http.StatusBadRequest, id, mcpBadVersion, "Unsupported protocol version",
				map[string]any{"supported": append([]string{mcpVersion}, mcpOlderVersions...), "requested": header})
			return
		}
	} else {
		// The headers mirror the body, so that what a proxy routes on is what the server acts on.
		if header == "" || header != asked {
			mcpRefuse(w, http.StatusBadRequest, id, mcpHeaderMismatch, "Header mismatch: the MCP-Protocol-Version header must be "+asked+", as in the body", nil)
			return
		}
		if asked != mcpVersion {
			mcpRefuse(w, http.StatusBadRequest, id, mcpBadVersion, "Unsupported protocol version", map[string]any{"supported": []string{mcpVersion}, "requested": asked})
			return
		}
		if _, ok := meta[metaClient]; !ok {
			mcpRefuse(w, http.StatusBadRequest, id, rpcInvalidParams, "params._meta has no "+metaClient+": every request must carry it, if only as {}", nil)
			return
		}
		if len(id) > 0 && r.Header.Get("Mcp-Method") != method {
			mcpRefuse(w, http.StatusBadRequest, id, mcpHeaderMismatch, "Header mismatch: the Mcp-Method header must be "+method+", as in the body", nil)
			return
		}
	}

	if len(id) == 0 {
		// A notification: nothing to answer. The older form sends notifications/initialized
		// after its handshake; the server keeps no state, so there is nothing to do with it.
		w.WriteHeader(http.StatusAccepted)
		return
	}

	var name string
	json.Unmarshal(req.Params["name"], &name)
	if modern && method == "tools/call" {
		if got := decodeHeaderValue(r.Header.Get("Mcp-Name")); got == "" || got != name {
			mcpRefuse(w, http.StatusBadRequest, id, mcpHeaderMismatch, "Header mismatch: the Mcp-Name header must be the tool's name, as in the body", nil)
			return
		}
	}

	// A result of the newer form says that it is complete; the older form has no such key.
	complete := func(result map[string]any) map[string]any {
		if modern {
			result["resultType"] = "complete"
		}
		return result
	}
	switch {
	case modern && method == "server/discover":
		mcpAnswer(w, http.StatusOK, id, complete(map[string]any{
			"supportedVersions": []string{mcpVersion},
			"capabilities":      map[string]any{"tools": map[string]any{}},
			"instructions":      mcpInstructions,
			"_meta":             map[string]any{metaServer: map[string]any{"name": serverName, "version": serverVersion}},
			"ttlMs":             mcpListTTLMs,
			"cacheScope":        "public",
		}), nil)

	case !modern && method == "initialize":
		// The client's version when the server speaks it, else the newest older one: the client decides.
		var version string
		json.Unmarshal(req.Params["protocolVersion"], &version)
		if !slices.Contains(mcpOlderVersions, version) {
			version = mcpOlderVersions[0]
		}
		mcpAnswer(w, http.StatusOK, id, map[string]any{
			"protocolVersion": version,
			"capabilities":    map[string]any{"tools": map[string]any{}},
			"serverInfo":      map[string]any{"name": serverName, "version": serverVersion},
			"instructions":    mcpInstructions,
		}, nil)

	case !modern && method == "ping":
		mcpAnswer(w, http.StatusOK, id, map[string]any{}, nil)

	case method == "tools/list":
		result := map[string]any{"tools": mcpTools}
		if modern {
			result["ttlMs"], result["cacheScope"] = mcpListTTLMs, "public"
		}
		mcpAnswer(w, http.StatusOK, id, complete(result), nil)

	case method == "tools/call":
		tool := findTool(name)
		if tool == nil {
			mcpRefuse(w, http.StatusOK, id, rpcInvalidParams, "Unknown tool: "+name, nil)
			return
		}
		args := map[string]json.RawMessage{}
		if raw, ok := req.Params["arguments"]; ok && string(raw) != "null" {
			if err := json.Unmarshal(raw, &args); err != nil {
				mcpRefuse(w, http.StatusOK, id, rpcInvalidParams, `"arguments" must be an object`, nil)
				return
			}
		}
		data, err := a.callTool(tool, args)
		var refused toolError
		switch {
		case errors.As(err, &refused):
			// A mistake the model can mend: said where the model reads it, not as a protocol error.
			mcpAnswer(w, http.StatusOK, id, complete(map[string]any{
				"content": []any{map[string]any{"type": "text", "text": string(refused)}},
				"isError": true,
			}), nil)
		case err != nil:
			log.Printf("mcp: tool %s: %v", name, err)
			mcpRefuse(w, http.StatusOK, id, rpcInternal, "the data could not be read", nil)
		default:
			text, _ := json.Marshal(data)
			mcpAnswer(w, http.StatusOK, id, complete(map[string]any{
				"content":           []any{map[string]any{"type": "text", "text": string(text)}},
				"structuredContent": data,
				"isError":           false,
			}), nil)
		}

	default:
		// The newer form answers 404 with a JSON-RPC body, so that a client can tell "no such
		// method" from "no MCP here". The older form expects the error with a 200.
		status := http.StatusOK
		if modern {
			status = http.StatusNotFound
		}
		mcpRefuse(w, status, id, rpcNoSuchMethod, "Method not found: "+method, nil)
	}
}
