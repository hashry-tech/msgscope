package main

import (
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func fetch(t *testing.T, app *App, method, path string) *httptest.ResponseRecorder {
	t.Helper()
	rec := httptest.NewRecorder()
	app.routes().ServeHTTP(rec, httptest.NewRequest(method, path, nil))
	return rec
}

func TestWebServesIndex(t *testing.T) {
	app, _ := newApp(t)
	rec := fetch(t, app, http.MethodGet, "/")
	if rec.Code != 200 || !strings.HasPrefix(rec.Header().Get("Content-Type"), "text/html") || !strings.Contains(rec.Body.String(), "<title>msgscope fleet</title>") {
		t.Fatalf("GET /: %d %q %q", rec.Code, rec.Header().Get("Content-Type"), rec.Body.String())
	}
	// index.html names the script files of this build. A browser must ask again after the server is replaced.
	if cc := rec.Header().Get("Cache-Control"); cc != "no-cache" {
		t.Errorf("GET /: Cache-Control %q, want no-cache", cc)
	}

	rec = fetch(t, app, http.MethodGet, "/_app/immutable/start.js")
	if rec.Code != 200 || !strings.Contains(rec.Header().Get("Content-Type"), "javascript") || rec.Body.String() != "console.log('the page')" {
		t.Errorf("a script file: %d %q %q", rec.Code, rec.Header().Get("Content-Type"), rec.Body.String())
	}
	// a file under _app/immutable has its content's hash in its name: it never changes
	if cc := rec.Header().Get("Cache-Control"); !strings.Contains(cc, "immutable") {
		t.Errorf("a script file: Cache-Control %q, want immutable", cc)
	}
	if rec = fetch(t, app, http.MethodGet, "/robots.txt"); rec.Code != 200 || !strings.HasPrefix(rec.Body.String(), "User-agent") {
		t.Errorf("GET /robots.txt: %d %q", rec.Code, rec.Body.String())
	}
	if rec = fetch(t, app, http.MethodHead, "/"); rec.Code != 200 || rec.Body.Len() != 0 {
		t.Errorf("HEAD /: %d with %d bytes, want 200 and no body", rec.Code, rec.Body.Len())
	}
	if rec = fetch(t, app, http.MethodPost, "/"); rec.Code != http.StatusMethodNotAllowed {
		t.Errorf("POST /: %d, want 405", rec.Code)
	}
}

// Edge case: reload of /device/car-2 in the browser. The page's own router reads the path.
func TestWebDeepLinkGetsIndex(t *testing.T) {
	app, _ := newApp(t)
	for _, path := range []string{"/device/car-2", "/device/my%20car%2F1", "/device/a.b", "/some/page/that/may/come"} {
		rec := fetch(t, app, http.MethodGet, path)
		if rec.Code != 200 || !strings.Contains(rec.Body.String(), "<title>msgscope fleet</title>") {
			t.Errorf("GET %s: %d %q, want index.html", path, rec.Code, rec.Body.String())
		}
		if cc := rec.Header().Get("Cache-Control"); cc != "no-cache" {
			t.Errorf("GET %s: Cache-Control %q, want no-cache", path, cc)
		}
	}
	// A script file that is not there is an old page asking for an old build. HTML would be
	// run as script: it gets 404.
	if rec := fetch(t, app, http.MethodGet, "/_app/immutable/gone.js"); rec.Code != 404 {
		t.Errorf("a script file that is not there: %d, want 404", rec.Code)
	}
	if rec := fetch(t, app, http.MethodGet, "/_app"); rec.Code != 404 { // a folder is not a page
		t.Errorf("GET /_app: %d, want 404", rec.Code)
	}
}

func TestWebDoesNotShadowTheApi(t *testing.T) {
	app, _ := newApp(t)
	rec := fetch(t, app, http.MethodGet, "/api/nothing")
	if rec.Code != 404 || !strings.Contains(rec.Body.String(), `"error"`) {
		t.Errorf("GET /api/nothing: %d %q, want 404 as JSON, not the page", rec.Code, rec.Body.String())
	}
	if rec = fetch(t, app, http.MethodGet, "/api/devices"); rec.Code != 200 || !strings.Contains(rec.Body.String(), `"devices"`) {
		t.Errorf("GET /api/devices: %d %q", rec.Code, rec.Body.String())
	}
	if rec = fetch(t, app, http.MethodGet, "/ingest"); rec.Code != http.StatusMethodNotAllowed {
		t.Errorf("GET /ingest: %d, want 405", rec.Code)
	}
	if code, answer := post(t, app, batch("car-1", "run-a", 1, 1)); code != 200 || answer["ok"] != true {
		t.Errorf("POST /ingest: %d %v", code, answer)
	}
}

// A server built without the page still runs: it takes batches and says how to get the page.
func TestWebNotBuilt(t *testing.T) {
	app, _ := newApp(t)
	app.web = nil
	rec := fetch(t, app, http.MethodGet, "/")
	if rec.Code != 200 || !strings.Contains(rec.Body.String(), "make web server") {
		t.Errorf("GET / with no page: %d %q, want a line that says how to build it", rec.Code, rec.Body.String())
	}
	if rec = fetch(t, app, http.MethodGet, "/device/car-2"); rec.Code != 404 {
		t.Errorf("GET /device/car-2 with no page: %d, want 404", rec.Code)
	}
	if code, _ := post(t, app, batch("car-1", "run-a", 1, 1)); code != 200 {
		t.Errorf("POST /ingest with no page: %d", code)
	}
}

// The page that is packed into this binary, if any, must be a whole one.
func TestWebPackedPage(t *testing.T) {
	page := packedPage()
	if page == nil {
		t.Skip("this build has no page: run `make web server`")
	}
	app, _ := newApp(t)
	app.web = page
	if rec := fetch(t, app, http.MethodGet, "/device/car-2"); rec.Code != 200 || !strings.Contains(rec.Body.String(), "_app/") {
		t.Errorf("the packed page: %d, and its index.html names no script", rec.Code)
	}
}
