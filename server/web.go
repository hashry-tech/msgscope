package main

import (
	"embed"
	"io/fs"
	"net/http"
	"path"
	"strconv"
	"strings"
)

// The page is a SvelteKit app built to plain files (web/build). `make server`
// copies them to server/webdist/app, and the line below packs that folder
// into the binary: one file to copy and run, and no Node where it runs.
//
//go:embed all:webdist
var packed embed.FS

// packedPage gives the page that is packed into this binary, or nil when the
// binary was built before the page was (`make web`).
func packedPage() fs.FS {
	page, err := fs.Sub(packed, "webdist/app")
	if err != nil {
		return nil
	}
	if _, err := fs.Stat(page, "index.html"); err != nil {
		return nil
	}
	return page
}

const noPage = `msgscope-server is running. Devices send to /ingest.
This binary was built without the page. Build both with: make web server
`

// Everything that is not /ingest or /api/: a file of the page if there is one
// of that name, else index.html. The page's own router then reads the path,
// so a reload of /device/car-2 works.
func (a *App) handleWeb(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		w.Header().Set("Allow", "GET")
		http.Error(w, "this address only takes GET", http.StatusMethodNotAllowed)
		return
	}
	if a.web == nil {
		if r.URL.Path != "/" {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Content-Type", "text/plain; charset=utf-8")
		w.Write([]byte(noPage))
		return
	}

	name := strings.TrimPrefix(path.Clean("/"+r.URL.Path), "/")
	if info, err := fs.Stat(a.web, name); name != "" && err == nil && !info.IsDir() {
		if strings.HasPrefix(name, "_app/immutable/") {
			// such a file has the hash of its content in its name: it never changes
			w.Header().Set("Cache-Control", "public, max-age=31536000, immutable")
		} else {
			w.Header().Set("Cache-Control", "no-cache")
		}
		http.ServeFileFS(w, r, a.web, name)
		return
	}
	// A file of the build that is not there is an old page asking for an old
	// build. It must not get HTML to run as script.
	if name == "_app" || strings.HasPrefix(name, "_app/") {
		http.NotFound(w, r)
		return
	}
	// index.html names the script files of this build, so the browser must
	// ask for it again each time. The path stays what the browser asked for.
	index, err := fs.ReadFile(a.web, "index.html")
	if err != nil {
		http.Error(w, "the page could not be read", http.StatusInternalServerError)
		return
	}
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Set("Content-Length", strconv.Itoa(len(index)))
	if r.Method != http.MethodHead {
		w.Write(index)
	}
}
