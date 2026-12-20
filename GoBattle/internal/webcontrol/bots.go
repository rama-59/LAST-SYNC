package webcontrol

import (
	"context"
	"encoding/json"
	"errors"
	"net/http"
	"os"
	"sync"
	"time"

	"hkframework/battle/internal/loadbot"
	"hkframework/battle/internal/lobbybot"
)

type botRequest struct {
	ID      string `json:"request_id"`
	Match   string `json:"match_id"`
	VM      string `json:"vm_id"`
	Mode    int    `json:"mode"`
	Count   int    `json:"count"`
	Seconds int    `json:"seconds"`
}
type botStatus struct {
	botRequest
	Phase    string    `json:"phase"`
	Started  time.Time `json:"started"`
	Deadline time.Time `json:"deadline"`
	Joined   int       `json:"joined"`
	Failed   int       `json:"failed"`
	Error    string    `json:"error,omitempty"`
}
type botManager struct {
	mu     sync.Mutex
	cfg    Config
	host   string
	runs   map[string]*botStatus
	order  []string
	active string
	cancel context.CancelFunc
	done   chan struct{}
	closed bool
	run    func(context.Context, lobbybot.Config) (loadbot.Result, error)
}

func newBotManager(c Config) *botManager {
	host, _ := os.Hostname()
	return &botManager{cfg: c, host: host, runs: map[string]*botStatus{}, run: lobbybot.Run}
}
func (b *botManager) statuses() []botStatus {
	b.mu.Lock()
	defer b.mu.Unlock()
	out := []botStatus{}
	for i := len(b.order) - 1; i >= 0; i-- {
		out = append(out, *b.runs[b.order[i]])
	}
	return out
}
func (b *botManager) start(req botRequest) (botStatus, int) {
	b.mu.Lock()
	defer b.mu.Unlock()
	if old := b.runs[req.ID]; old != nil {
		if old.botRequest != req {
			return botStatus{Error: "request_id conflict"}, 409
		}
		return *old, 200
	}
	if b.closed || b.active != "" {
		return botStatus{Error: "one bot run at a time; stop and wait for completion"}, 409
	}
	if len(b.order) >= 32 {
		return botStatus{Error: "run history full; restart web service after checking results"}, 503
	}
	ctx, cancel := context.WithCancel(context.Background())
	b.cancel, b.done, b.active = cancel, make(chan struct{}), req.ID
	now := time.Now()
	preparation := 30 * time.Second
	concurrency := 8
	if req.Mode != 0 {
		preparation = 180 * time.Second
		concurrency = req.Count
	}
	status := &botStatus{botRequest: req, Phase: "running", Started: now, Deadline: now.Add(time.Duration(req.Seconds)*time.Second + preparation + time.Second)}
	b.runs[req.ID] = status
	b.order = append(b.order, req.ID)
	go func() {
		cfg := lobbybot.Config{
			LobbyURL: b.cfg.LobbyURL, LobbyConnectAddress: b.cfg.LobbyConnectAddress, BattleHost: b.cfg.BattleHost,
			MatchID: req.Match, MatchMode: req.Mode, MapDirectory: b.cfg.MapDirectory, NamePrefix: "webbot", LobbyConcurrency: concurrency,
			Config: loadbot.Config{Bots: req.Count, Duration: time.Duration(req.Seconds) * time.Second,
				PreparationTimeout: preparation, Warmup: 0, Ramp: 10 * time.Millisecond, Seed: 1, PlayMatch: req.Mode != 0},
		}
		result, err := b.run(ctx, cfg)
		b.mu.Lock()
		defer b.mu.Unlock()
		defer close(b.done)
		defer cancel()
		status.Joined = result.Joined
		status.Failed = req.Count - result.Joined
		for _, bot := range result.Bots {
			if bot.Joined && bot.Error != "" {
				status.Failed++
			}
		}
		if status.Phase == "stopping" {
			status.Phase = "stopped"
		} else {
			status.Phase = "completed"
			if err != nil || status.Failed > 0 {
				status.Phase = "failed"
				status.Error = "some bots could not complete; check mode, waiting players, available worker, TLS and lobby capacity"
			}
		}
		b.active = ""
	}()
	return *status, 202
}
func (b *botManager) stop(id string) (botStatus, int) {
	b.mu.Lock()
	defer b.mu.Unlock()
	run := b.runs[id]
	if run == nil {
		return botStatus{Error: "unknown bot run"}, 404
	}
	if b.active == id {
		run.Phase = "stopping"
		b.cancel()
	}
	return *run, 200
}
func (b *botManager) close(ctx context.Context) error {
	b.mu.Lock()
	b.closed = true
	if b.active == "" {
		b.mu.Unlock()
		return nil
	}
	b.runs[b.active].Phase = "stopping"
	b.cancel()
	done := b.done
	b.mu.Unlock()
	select {
	case <-done:
		return nil
	case <-ctx.Done():
		return ctx.Err()
	}
}
func (s *Server) handleBots(w http.ResponseWriter, r *http.Request) {
	if r.URL.Path == "/api/bots" && r.Method == "GET" {
		writeJSON(w, 200, map[string]any{"runs": s.bots.statuses()})
		return
	}
	if r.URL.Path == "/api/bots/stop" && r.Method == "POST" {
		var req struct {
			ID string `json:"request_id"`
		}
		if !decodeBody(w, r, &req) {
			return
		}
		if !hexID(req.ID, 32) {
			fail(w, 400, "invalid run ID")
			return
		}
		status, code := s.bots.stop(req.ID)
		writeJSON(w, code, status)
		return
	}
	if r.URL.Path != "/api/bots/start" || r.Method != "POST" {
		fail(w, 404, "unknown bot operation")
		return
	}
	var req botRequest
	if !decodeBody(w, r, &req) {
		return
	}
	if s.cfg.LobbyURL == "" {
		fail(w, 503, "bot lobby is not configured")
		return
	}
	if !hexID(req.ID, 32) || req.Count < 1 || req.Count > s.cfg.MaxBots || req.Seconds < 1 || req.Seconds > 1800 || !req.validTarget() {
		fail(w, 400, "bot count, duration or target out of range")
		return
	}
	// Repeated IDs retrieve the retained result even if the match has since ended.
	s.bots.mu.Lock()
	old := s.bots.runs[req.ID]
	s.bots.mu.Unlock()
	if old != nil {
		status, code := s.bots.start(req)
		writeJSON(w, code, status)
		return
	}
	if req.Mode == 0 {
		if err := s.checkWaiting(r.Context(), req); err != nil {
			fail(w, 409, err.Error())
			return
		}
	}
	status, code := s.bots.start(req)
	writeJSON(w, code, status)
}

// validTarget は通常のモード待機列と、既存試合への参加先指定を検証します。
func (req botRequest) validTarget() bool {
	if req.Mode == 0 {
		return identifier(req.Match) && identifier(req.VM)
	}
	if req.Mode < 1 || req.Mode > 5 || req.Match != "" || req.VM != "" {
		return false
	}
	capacity := req.Mode * 2
	if req.Mode == 5 {
		capacity = 100
	}
	return req.Count <= capacity
}
func (s *Server) checkWaiting(ctx context.Context, req botRequest) error {
	code, data, err := s.upstream(ctx, "GET", "/v1/servers", "", "", nil)
	var reply struct {
		Servers []struct {
			VM       string `json:"vm_id"`
			Match    string `json:"match_id"`
			Phase    string `json:"match_phase"`
			Players  int    `json:"players"`
			Capacity int    `json:"capacity"`
			Open     bool   `json:"admission_open"`
		} `json:"servers"`
	}
	if err != nil || code != 200 || json.Unmarshal(data, &reply) != nil {
		return errors.New("cannot verify waiting match")
	}
	for _, row := range reply.Servers {
		if row.Match == req.Match && row.VM == req.VM && row.Phase == "waiting" && row.Open && row.Players >= 0 && row.Capacity > 0 && row.Capacity <= 100 && req.Count <= row.Capacity-row.Players {
			return nil
		}
	}
	return errors.New("selected match is not accepting this many bots; refresh (updated lobby required)")
}
