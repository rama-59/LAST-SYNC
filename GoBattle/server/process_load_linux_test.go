package server

import (
	"context"
	"testing"
	"time"
)

func TestFleetLinuxProcessAndGuestLoad(t *testing.T) {
	var server Server
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan struct{})
	go func() { defer close(done); server.sampleProcessLoad(ctx) }()
	defer func() { cancel(); <-done }()
	deadline := time.NewTimer(7 * time.Second)
	defer deadline.Stop()
	ticker := time.NewTicker(30 * time.Millisecond)
	defer ticker.Stop()
	for {
		select {
		case <-deadline.C:
			t.Fatal("no complete Linux process/guest sample")
		case <-ticker.C:
			load := server.processLoad.Load()
			if load == nil || load.CPU == nil || load.GuestCPU == nil {
				continue
			}
			if *load.CPU < 0 || *load.GuestCPU < 0 || *load.GuestCPU > 100 || load.RSS == 0 || load.GuestUsed == 0 || load.GuestUsed > load.GuestTotal {
				t.Fatalf("invalid load: %+v", load)
			}
			return
		}
	}
}
