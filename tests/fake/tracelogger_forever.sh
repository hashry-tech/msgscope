#!/bin/sh
# Stands in for a tracelogger that keeps running: writes a recorded trace, then stays alive
# with its output open, until it is told to stop.
cat tests/fixtures/t3a.kev
exec sleep 600
