package main

import (
	"context"
	"log"
	"time"
)

// deleteOld removes what is older than the server keeps: summary rows after
// keepSummaries, single calls after keepCalls, and a device that has no row
// left and has not sent for keepSummaries.
func (a *App) deleteOld(keepSummaries, keepCalls time.Duration) (Deleted, error) {
	now := a.now()
	return a.store.DeleteOld(now.Add(-keepSummaries).UnixMilli(), now.Add(-keepCalls).UnixMilli(), now.Add(-keepSummaries).UnixMilli())
}

// runRetention deletes old rows once at start and then once per `every`,
// until ctx ends.
func (a *App) runRetention(ctx context.Context, every time.Duration) {
	tick := time.NewTicker(every)
	defer tick.Stop()
	for {
		gone, err := a.deleteOld(a.cfg.KeepSummaries, a.cfg.KeepCalls)
		switch {
		case err != nil:
			log.Printf("old rows: %v", err)
		case gone != (Deleted{}):
			log.Printf("old rows: deleted %d summary rows, %d calls, %d devices", gone.Sums, gone.Calls, gone.Devices)
		}
		select {
		case <-ctx.Done():
			return
		case <-tick.C:
		}
	}
}
