package lobby

import (
	"context"
	"encoding/json"
	"io"
	"math"
	"net/http"
	"strings"
	"sync"
	"time"
)

type fleetPool interface {
	FleetSlots() []FleetSlot
	FleetHistory() []FleetSlot
	SetFleetLimit(string, int) error
}

type fleetProcessReading struct {
	CPU        *float64 `json:"cpu_pct,omitempty"`
	RSS        uint64   `json:"rss_bytes,omitempty"`
	GuestCPU   *float64 `json:"guest_cpu_pct,omitempty"`
	GuestUsed  uint64   `json:"guest_used_bytes,omitempty"`
	GuestTotal uint64   `json:"guest_total_bytes,omitempty"`
}

type fleetMatchReading struct {
	Playing bool                 `json:"playing"`
	Load    *fleetProcessReading `json:"process_load,omitempty"`
	Players *int                 `json:"connected_clients,omitempty"`
}

type fleetLoadTotal struct {
	At        int64    `json:"at"`
	Matches   int      `json:"matches"`
	Players   int      `json:"players"`
	Responded int      `json:"responded"`
	CPU       float64  `json:"cpu_pct"`
	CPUCount  int      `json:"cpu_count"`
	RSS       uint64   `json:"rss_bytes"`
	RSSCount  int      `json:"rss_count"`
	GuestCPU  *float64 `json:"guest_cpu_pct,omitempty"`
	GuestUsed uint64   `json:"guest_used_bytes,omitempty"`
}

func (s *fleetLoadTotal) add(reading fleetMatchReading) {
	s.Matches++
	if reading.Players != nil {
		s.Responded++
		s.Players += *reading.Players
	}
	if r := reading.Load; r != nil {
		if r.CPU != nil && *r.CPU >= 0 && !math.IsNaN(*r.CPU) && !math.IsInf(*r.CPU, 0) {
			s.CPU += *r.CPU
			s.CPUCount++
		}
		if r.RSS > 0 {
			s.RSS += r.RSS
			s.RSSCount++
		}
	}
}

const fleetHistorySize = 360 // Thirty minutes at five-second intervals.

type fleetMonitor struct {
	lobby    *Lobby
	pool     fleetPool
	stop     context.CancelFunc
	done     chan struct{}
	mu       sync.Mutex
	changeMu sync.Mutex
	samples  []fleetLoadTotal
	byVM     map[string][]fleetLoadTotal
	readings map[string]fleetMatchReading
}

func startFleetMonitor(l *Lobby, pool fleetPool) *fleetMonitor {
	ctx, cancel := context.WithCancel(l.ctx)
	m := &fleetMonitor{lobby: l, pool: pool, stop: cancel, done: make(chan struct{})}
	go func() {
		defer close(m.done)
		ticker := time.NewTicker(5 * time.Second)
		defer ticker.Stop()
		for {
			m.collect(ctx)
			select {
			case <-ctx.Done():
				return
			case <-ticker.C:
			}
		}
	}()
	return m
}

type fleetAdminReader interface {
	AdminForMatch(context.Context, string, string, string, []byte) (int, []byte, error)
}

func (m *fleetMonitor) collect(ctx context.Context) {
	slots := m.pool.FleetSlots()
	at := time.Now().UnixMilli()
	type target struct {
		id      string
		worker  fleetAdminReader
		playing bool
	}
	var targets []target
	m.lobby.mu.Lock()
	for _, s := range slots {
		if !s.Busy || s.MatchID == "" {
			continue
		}
		var reader fleetAdminReader
		playing := false
		if match := m.lobby.matches[s.MatchID]; match != nil && match.worker != nil && workerVMID(match.worker) == s.SlotID {
			reader, _ = match.worker.(fleetAdminReader)
			playing = match.started
		}
		targets = append(targets, target{s.MatchID, reader, playing})
	}
	m.lobby.mu.Unlock()
	ctx, cancel := context.WithTimeout(ctx, 1500*time.Millisecond)
	defer cancel()
	type result struct {
		id      string
		reading fleetMatchReading
	}
	results := make(chan result, len(targets))
	for _, t := range targets {
		if t.worker == nil {
			results <- result{id: t.id}
			continue
		}
		go func(t target) {
			r := result{id: t.id}
			code, body, err := t.worker.AdminForMatch(ctx, t.id, http.MethodGet, "/v1/state", nil)
			if err == nil && code == http.StatusOK {
				var parsed fleetMatchReading
				if json.Unmarshal(body, &parsed) == nil && parsed.Players != nil && *parsed.Players >= 0 {
					parsed.Playing = t.playing
					r.reading = parsed
				}
			}
			results <- r
		}(t)
	}
	total := fleetLoadTotal{At: at}
	readings := make(map[string]fleetMatchReading, len(targets))
	for range targets {
		r := <-results
		total.add(r.reading)
		readings[r.id] = r.reading
	}
	groups := map[string]fleetLoadTotal{}
	for _, s := range slots {
		group := groups[s.VM]
		group.At = at
		if s.Busy && s.MatchID != "" {
			r := readings[s.MatchID]
			group.add(r)
			if r.Load != nil {
				// Every process sees the same guest. Account for each guest gauge once.
				if group.GuestCPU == nil {
					group.GuestCPU = r.Load.GuestCPU
				}
				if group.GuestUsed == 0 {
					group.GuestUsed = r.Load.GuestUsed
				}
			}
		}
		groups[s.VM] = group
	}
	m.mu.Lock()
	m.samples = appendFleetSample(m.samples, total)
	if m.byVM == nil {
		m.byVM = make(map[string][]fleetLoadTotal, len(groups))
	}
	for vm, g := range groups {
		m.byVM[vm] = appendFleetSample(m.byVM[vm], g)
	}
	m.readings = readings
	m.mu.Unlock()
}

func appendFleetSample(history []fleetLoadTotal, sample fleetLoadTotal) []fleetLoadTotal {
	if len(history) == fleetHistorySize {
		copy(history, history[1:])
		history = history[:fleetHistorySize-1]
	}
	return append(history, sample)
}

type fleetSlotView struct {
	VM    string `json:"vm"`
	Role  string `json:"role"`
	Slot  string `json:"slot"`
	Port  int    `json:"port"`
	Limit int    `json:"limit"`
	Match string `json:"match,omitempty"`
	Mode  byte   `json:"mode,omitempty"`
	Start int64  `json:"start,omitempty"`
	End   int64  `json:"end,omitempty"`
}

func fleetSlotViews(slots []FleetSlot) []fleetSlotView {
	rows := make([]fleetSlotView, 0, len(slots))
	for _, s := range slots {
		row := fleetSlotView{VM: s.VM, Role: s.Role, Slot: s.SlotID, Port: s.Port, Limit: s.Limit, Match: s.MatchID, Mode: s.Mode}
		if !s.Started.IsZero() {
			row.Start = s.Started.UnixMilli()
		}
		if !s.Ended.IsZero() {
			row.End = s.Ended.UnixMilli()
		}
		rows = append(rows, row)
	}
	return rows
}

func (a *AdminEndpoint) handleFleet(w http.ResponseWriter, r *http.Request) bool {
	const vmPrefix = "/v1/fleet/history/"
	selectedVM := strings.TrimPrefix(r.URL.Path, vmPrefix)
	singleVM := strings.HasPrefix(r.URL.Path, vmPrefix) && (fleetName.MatchString(selectedVM) || identifier(selectedVM))
	if r.URL.Path != "/v1/fleet" && r.URL.Path != "/v1/fleet/limit" && !singleVM {
		return false
	}
	m := a.fleet
	if m == nil {
		adminFailure(w, 503, "VM fleet monitoring is unavailable for this provider")
		return true
	}
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	if r.URL.Path == "/v1/fleet" || singleVM {
		if r.Method != http.MethodGet {
			adminFailure(w, 405, "GET required")
			return true
		}
		m.mu.Lock()
		source := m.samples
		if singleVM {
			var ok bool
			source, ok = m.byVM[selectedVM]
			if !ok {
				m.mu.Unlock()
				adminFailure(w, 404, "VM measurements unavailable")
				return true
			}
		}
		history := append([]fleetLoadTotal{}, source...)
		readings := m.readings // Replaced, never mutated after publication.
		m.mu.Unlock()
		spans := m.pool.FleetHistory()
		if len(spans) > 256 {
			spans = spans[len(spans)-256:]
		}
		_ = json.NewEncoder(w).Encode(map[string]any{"slots": fleetSlotViews(m.pool.FleetSlots()), "finished": fleetSlotViews(spans), "readings": readings, "samples": history})
		return true
	}
	if r.Method != http.MethodPost {
		adminFailure(w, 405, "POST required")
		return true
	}
	if r.Header.Get("Content-Type") != "application/json" {
		adminFailure(w, 415, "application/json required")
		return true
	}
	var update struct {
		VM       string `json:"vm"`
		Limit    *int   `json:"limit"`
		Expected *int   `json:"expected_limit"`
	}
	d := json.NewDecoder(http.MaxBytesReader(w, r.Body, 4096))
	d.DisallowUnknownFields()
	if d.Decode(&update) != nil || d.Decode(new(any)) != io.EOF || (!fleetName.MatchString(update.VM) && !identifier(update.VM)) || update.Limit == nil || update.Expected == nil || *update.Limit < 0 || *update.Expected < 0 {
		adminFailure(w, 400, "invalid VM limit request")
		return true
	}
	m.changeMu.Lock()
	defer m.changeMu.Unlock()
	for _, s := range m.pool.FleetSlots() {
		if s.VM != update.VM {
			continue
		}
		if s.Limit != *update.Expected {
			adminFailure(w, 409, "limit changed; refresh the VM")
			return true
		}
		if err := m.pool.SetFleetLimit(update.VM, *update.Limit); err != nil {
			adminFailure(w, 409, err.Error())
			return true
		}
		m.lobby.mu.Lock()
		m.lobby.dispatchLocked()
		m.lobby.mu.Unlock()
		_ = json.NewEncoder(w).Encode(map[string]int{"limit": *update.Limit})
		return true
	}
	adminFailure(w, 404, "unknown VM")
	return true
}
