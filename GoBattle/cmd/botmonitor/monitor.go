// ロビー経由のBOT実行を1組だけ所有する。監視画面が閉じても再接続できる。
package main

import (
	"context"
	"errors"
	"fmt"
	"net"
	"net/url"
	"strconv"
	"sync"
	"time"

	"hkframework/battle/internal/loadbot"
	"hkframework/battle/internal/lobbybot"
)

type settings struct {
	Count       int
	Mode        int
	Lobby       string
	LAN         string
	Private     bool
	Manual      bool
	WaitSeconds int
	Seconds     int
	RampMS      int
}

func (s settings) config() (lobbybot.Config, error) {
	var cfg lobbybot.Config
	if s.Count < 1 || s.Count > loadbot.MaxBots {
		return cfg, errors.New("BOT数は1〜100体です")
	}
	if s.Mode < 1 || s.Mode > 5 {
		return cfg, errors.New("対戦形式を選択してください")
	}
	if s.Seconds < 1 || s.Seconds > 3600 || s.WaitSeconds < 1 || s.WaitSeconds > 3600 {
		return cfg, errors.New("入場期限と対戦時間は1〜3600秒です")
	}
	if s.RampMS < 0 || s.RampMS > 1000 {
		return cfg, errors.New("接続間隔は0〜1000msです")
	}
	if s.Private {
		s.Lobby = privateURL
	}
	u, err := url.Parse(s.Lobby)
	if err != nil || u.Hostname() == "" || u.User != nil || u.Path != "" || u.RawQuery != "" || u.Fragment != "" {
		return cfg, errors.New("ロビーURLには接続先とポートだけを指定してください")
	}
	port, err := strconv.Atoi(u.Port())
	if err != nil || port < 1 || port > 65535 {
		return cfg, errors.New("ロビーのポート番号が不正です")
	}
	if u.Scheme != "tls" {
		if u.Scheme != "tcp" || !net.ParseIP(u.Hostname()).IsLoopback() {
			return cfg, errors.New("外部ロビーには tls://、同じPC内では tcp://127.0.0.1:ポート を指定してください")
		}
	}
	if s.LAN != "" {
		ip := net.ParseIP(s.LAN)
		if u.Scheme != "tls" || !ip.IsPrivate() {
			return cfg, errors.New("LAN接続にはTLSロビーのURLとプライベートIPを指定してください")
		}
		cfg.LobbyConnectAddress = net.JoinHostPort(s.LAN, u.Port())
		cfg.BattleHost = s.LAN
	}
	cfg.LobbyURL = s.Lobby
	cfg.MatchMode = s.Mode
	cfg.NamePrefix = "HKBot"
	// Readyを送った全員が割り当てを待つ。枠を絞るとBRの100人が揃わない。
	cfg.LobbyConcurrency = s.Count
	cfg.Config = loadbot.Config{
		Bots: s.Count, PlayMatch: true, Seed: 1,
		Ramp:               time.Duration(s.RampMS) * time.Millisecond,
		PreparationTimeout: time.Duration(s.WaitSeconds) * time.Second,
		Duration:           time.Duration(s.Seconds) * time.Second,
	}
	return cfg, nil
}

type row struct {
	Name, State, Match, Error                        string
	ID                                               uint32
	HP, Kills                                        uint16
	Snapshots, Commands, Bytes, Invalid, DeltaErrors uint64
	Ack                                              uint32
	AgeMS                                            int64
	Stalled                                          bool
}

type report struct {
	Run                       uint64
	Running, Manual, Stopping bool
	Settings                  settings
	Started, Ended            time.Time
	Error                     string
	Rows                      []row
}

type monitor struct {
	mu      sync.Mutex
	current report
	cancel  context.CancelFunc
	gate    chan struct{}
	done    chan struct{}
}

func (m *monitor) snapshot() report {
	m.mu.Lock()
	defer m.mu.Unlock()
	out := m.current
	out.Rows = append([]row{}, out.Rows...)
	return out
}

func (m *monitor) lobby(index int, state, match string) {
	m.mu.Lock()
	defer m.mu.Unlock()
	r := &m.current.Rows[index]
	r.State = state
	r.Match = match
}

func (m *monitor) update(p loadbot.Progress) {
	m.mu.Lock()
	defer m.mu.Unlock()
	b := p.Result
	r := &m.current.Rows[b.Index]
	r.ID, r.HP, r.Kills = b.ClientID, p.HP, b.Kills
	r.Snapshots, r.Commands, r.Ack = b.Snapshots, b.Commands, b.LastProcessed
	r.Bytes, r.Invalid, r.DeltaErrors = b.ReceivedBytes, b.InvalidPackets, b.DeltaFailures
	// 画面のポーリング間隔を通信遅延に含めず、BOTが状態を採取した時点で判定する。
	r.AgeMS = b.LastSnapshotAgeMS
	r.Stalled = false
	if b.Transferred {
		r.Stalled = r.AgeMS >= 1000
		if r.AgeMS < 0 {
			r.Stalled = time.Since(b.JoinedAt) >= time.Second
		}
	}
	if p.Done {
		switch {
		case m.current.Stopping:
			r.State = "stopped"
		case b.Error != "":
			r.Error = r.State + " / " + b.Error
			r.State = "error"
		case !b.Transferred:
			r.State, r.Error = "error", "入場未完了"
		case p.Finished:
			r.State = "finished"
		case r.Stalled:
			r.State, r.Error = "error", "Snapshotの受信が停止したまま対戦上限に到達"
		default:
			r.State = "elapsed"
		}
		return
	}
	switch {
	case !b.Transferred:
		r.State = "assigned"
	case !p.Started:
		r.State = "loading"
	default:
		r.State = "playing"
	}
}

func (m *monitor) start(parent context.Context, s settings) error {
	cfg, err := s.config()
	if err != nil {
		return err
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.current.Running {
		return errors.New("実行中のBOTを停止してから開始してください")
	}
	ctx, cancel := context.WithCancel(parent)
	m.cancel = cancel
	m.done = make(chan struct{})
	if s.Manual {
		m.gate = make(chan struct{})
		cfg.ReadyGate = m.gate
	}
	cfg.OnLobby = m.lobby
	cfg.OnProgress = m.update
	if s.Private {
		s.Lobby = privateURL
	}
	m.current = report{Run: m.current.Run + 1, Running: true, Manual: s.Manual, Settings: s, Started: time.Now(), Rows: make([]row, s.Count)}
	for i := range m.current.Rows {
		m.current.Rows[i] = row{Name: fmt.Sprintf("%s-%04d", cfg.NamePrefix, i), State: "pending", AgeMS: -1}
	}
	go m.execute(ctx, cfg, s.Private)
	return nil
}

func (m *monitor) execute(ctx context.Context, cfg lobbybot.Config, private bool) {
	var err error
	var closeLobby func()
	if private {
		closeLobby, err = startPrivateLobby(ctx)
	}
	if err == nil {
		_, err = lobbybot.Run(ctx, cfg)
	}
	if closeLobby != nil {
		closeLobby()
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	for i := range m.current.Rows {
		r := &m.current.Rows[i]
		if r.State != "pending" {
			continue
		}
		if m.current.Stopping {
			r.State = "stopped"
		} else {
			r.State = "error"
		}
	}
	if err != nil && !m.current.Stopping {
		m.current.Error = err.Error()
	}
	m.current.Running = false
	m.current.Stopping = false
	m.current.Manual = false
	m.current.Ended = time.Now()
	m.gate = nil
	m.cancel()
	close(m.done)
}

func (m *monitor) control(run uint64, action string) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	if !m.current.Running || m.current.Run != run || m.current.Stopping {
		return errors.New("対象の実行は終了または停止処理中です")
	}
	if action == "stop" {
		m.current.Stopping = true
		m.cancel()
		return nil
	}
	if action != "ready" || m.gate == nil {
		return errors.New("手動待機中の実行がありません")
	}
	close(m.gate)
	m.gate = nil
	m.current.Manual = false
	return nil
}

func (m *monitor) shutdown() {
	m.mu.Lock()
	done := m.done
	if m.current.Running {
		m.current.Stopping = true
		m.cancel()
	}
	m.mu.Unlock()
	if done != nil {
		<-done
	}
}
