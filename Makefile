# msgscope build.
#
#   make             build for QNX 8.0, x86_64 and aarch64 (needs the QNX environment)
#   make host        msgscope for this machine: it can replay a trace, not record one
#   make host-test   build and run every C suite and the command-line tests with this machine's gcc
#   make names       make src/msgnames_gen.h again from the SDP's headers
#   make tutorial    build the programs of docs/tutorial-live-trace.md into build/x86_64/tutorial
#   make server      build the fleet server into build/server (needs Go)
#   make server-test run the Go tests of the fleet server (needs Go)
#   make web         build the fleet page into web/build (needs Node)
#   make clean
#
# Load the QNX environment first:  source ~/qnx800/qnxsdp-env.sh

QNX_ARCHS := x86_64 aarch64le
CFLAGS    := -Wall -Wextra -O2 -g

# Every program is built only when its sources exist.
SRC   := $(wildcard src/*.c)
HDR   := $(wildcard src/*.h)      # a changed header builds msgscope again too
DEMOS := $(patsubst demo/%.c,%,$(wildcard demo/*.c))
PROGS := $(DEMOS) $(if $(wildcard src/main.c),msgscope)

# The decoder and the tracker are plain C with no QNX header, so these build with any gcc.
HOST_TESTS := $(wildcard tests/test_*.c)
HOST_SRC   := $(filter-out src/main.c,$(wildcard src/*.c))

.PHONY: all host host-test clean check-qnx names tutorial
all: check-qnx $(foreach a,$(QNX_ARCHS),$(addprefix build/$(a)/,$(PROGS)))

# The four programs of docs/tutorial-live-trace.md, for an x86_64 target.
# Each is one file and includes QNX headers, so there is no laptop build.
tutorial: check-qnx $(patsubst tutorial/%.c,build/x86_64/tutorial/%,$(wildcard tutorial/*.c))
build/x86_64/tutorial/%: tutorial/%.c
	@mkdir -p $(@D)
	qcc -Vgcc_ntox86_64 $(CFLAGS) -o $@ $<

# The names of message types and error numbers, read from the SDP's headers.
# The written file is kept in the repo: run this only for a new SDP.
names: check-qnx
	python3 tools/gen_names.py "$$QNX_TARGET/usr/include" src/msgnames_gen.h

check-qnx:
	@if [ -z "$$QNX_HOST" ]; then echo "QNX environment not loaded. Run: source ~/qnx800/qnxsdp-env.sh"; exit 1; fi

# msgscope decodes the trace stream itself: no trace library is linked. libsocket is
# QNX's own socket library (socket() and connect() are not in its C library); --push needs it.
build/%/msgscope: $(SRC) $(HDR)
	@mkdir -p $(@D)
	qcc -Vgcc_nto$* $(CFLAGS) -o $@ $(SRC) -lsocket

# Every demo/demo_*.c is one program, built for each CPU type: one rule per type.
define demo_rule
build/$(1)/demo_%: demo/demo_%.c demo/demo.h
	@mkdir -p $$(@D)
	qcc -Vgcc_nto$(1) $$(CFLAGS) -o $$@ $$<
endef
$(foreach a,$(QNX_ARCHS),$(eval $(call demo_rule,$(a))))

# Each tests/test_*.c is its own program. The address and undefined-behaviour
# checkers are on, so a bad pointer in the tracker fails a test. The msgscope
# built with them is build/host/msgscope-checked: `make host` builds the plain
# one, which is several times faster and is what tools/fleet_sim.sh runs.
HOST_CFLAGS := -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -g -pthread -fsanitize=address,undefined -fno-sanitize-recover=all

host-test:
ifeq ($(strip $(HOST_TESTS)),)
	@echo "No host tests yet."
else
	@mkdir -p build/host
	@set -e; for t in $(HOST_TESTS); do \
	  b=build/host/$$(basename $$t .c); \
	  gcc $(HOST_CFLAGS) -o $$b $$t $(HOST_SRC); \
	  $$b; \
	done
	@if [ -f src/main.c ] && [ -f tests/test_cli.sh ]; then \
	  gcc $(HOST_CFLAGS) -o build/host/msgscope-checked $(SRC) && sh tests/test_cli.sh build/host/msgscope-checked; \
	fi
endif

# msgscope built for this machine. It cannot trace here, but it can replay: build/host/msgscope --read FILE
host: build/host/msgscope
build/host/msgscope: $(SRC) $(HDR)
	@mkdir -p $(@D)
	gcc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -O2 -g -pthread -o $@ $(SRC)

# ---- the fleet viewer: a Go server in server/, and its page in web/ (docs/fleet-setup.md)
# Go 1.26 or newer, and Node 22.17 or newer. Neither is needed for msgscope itself.
GO ?= go

.PHONY: web server server-test
web:
	cd web && npm install --no-fund --no-audit && npm run build

server-test:
	cd server && $(GO) vet ./... && $(GO) test ./...

# The server for this machine. For a Windows program: make server GOOS=windows
# The page that `make web` built is copied in and packed into the binary. With
# no built page the server still builds, and says at its start that it has none.
server:
	@mkdir -p build/server
	@rm -rf server/webdist/app
	@if [ -f web/build/index.html ]; then cp -r web/build server/webdist/app; \
	 else echo "no built page in web/build: this server will have no page (run: make web)"; fi
	cd server && $(GO) build -o ../build/server/msgscope-server$(if $(filter windows,$(GOOS)),.exe) .

clean:
	rm -rf build server/webdist/app
