package server

import (
	"context"
	"fmt"
	"os"
	"strconv"
	"strings"
	"syscall"
	"time"
)

type cpuReading struct {
	at          time.Time
	process     int64
	total, idle uint64
}

// Sample off the simulation goroutine. Only publish fully constructed immutable readings.
func (server *Server) sampleProcessLoad(ctx context.Context) {
	ticker := time.NewTicker(2 * time.Second)
	defer ticker.Stop()
	var previous cpuReading
	for {
		load := new(processLoad)
		now := cpuReading{at: time.Now(), process: -1}
		var usage syscall.Rusage
		if syscall.Getrusage(syscall.RUSAGE_SELF, &usage) == nil {
			now.process = usage.Utime.Nano() + usage.Stime.Nano()
			if !previous.at.IsZero() && previous.process >= 0 && now.process >= previous.process {
				pct := 100 * float64(now.process-previous.process) / float64(now.at.Sub(previous.at))
				load.CPU = &pct
			}
		}
		if data, err := os.ReadFile("/proc/self/statm"); err == nil {
			var size, resident uint64
			if _, err := fmt.Sscan(string(data), &size, &resident); err == nil {
				load.RSS = resident * uint64(os.Getpagesize())
			}
		}
		if data, err := os.ReadFile("/proc/stat"); err == nil {
			line, _, _ := strings.Cut(string(data), "\n")
			fields := strings.Fields(line)
			// The guest and guest_nice columns repeat time already in user/nice.
			if len(fields) >= 9 && fields[0] == "cpu" {
				for i, field := range fields[1:9] {
					n, err := strconv.ParseUint(field, 10, 64)
					if err != nil {
						now.total = 0
						break
					}
					now.total += n
					if i == 3 || i == 4 {
						now.idle += n
					}
				}
			}
			if previous.total > 0 && now.total > previous.total && now.idle >= previous.idle {
				total, idle := now.total-previous.total, now.idle-previous.idle
				if idle <= total {
					pct := 100 * float64(total-idle) / float64(total)
					load.GuestCPU = &pct
				}
			}
		}
		if data, err := os.ReadFile("/proc/meminfo"); err == nil {
			var available uint64
			for _, line := range strings.Split(string(data), "\n") {
				fields := strings.Fields(line)
				if len(fields) != 3 || fields[2] != "kB" {
					continue
				}
				switch fields[0] {
				case "MemTotal:":
					kb, _ := strconv.ParseUint(fields[1], 10, 64)
					load.GuestTotal = kb * 1024
				case "MemAvailable:":
					kb, err := strconv.ParseUint(fields[1], 10, 64)
					if err == nil {
						available = kb * 1024
					}
				}
			}
			if available > 0 && load.GuestTotal >= available {
				load.GuestUsed = load.GuestTotal - available
			}
		}
		server.processLoad.Store(load)
		previous = now
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
		}
	}
}
