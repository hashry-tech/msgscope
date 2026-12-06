The built page goes here, in the folder "app".

`make web` builds the page to web/build. `make server` copies that to
server/webdist/app and packs it into the msgscope-server binary (server/web.go).

This file is here so that the folder exists and the server builds before the
page was ever built. Such a server runs, and says that it has no page.
