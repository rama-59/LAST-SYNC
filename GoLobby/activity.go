package lobby

import (
	"encoding/base64"
	"encoding/json"
	"net/http"
	"strconv"
	"strings"
	"time"
)

const activityCapacity = 2048

// activityEntry は管理画面に必要な公開名と接続単位のIDだけを持ち、アドレスや参加券を保持しない。
type activityEntry struct {
	Seq       uint64 `json:"seq"`
	At        int64  `json:"at"`
	Kind      string `json:"kind"`
	Player    string `json:"player,omitempty"`
	Name      string `json:"name,omitempty"`
	Match     string `json:"match,omitempty"`
	Text      string `json:"text,omitempty"`
	Other     string `json:"other,omitempty"`
	OtherName string `json:"other_name,omitempty"`
}

// activityLog はロビーのmuで保護する。過去のチャット保存ファイルは再読込しない。
type activityLog struct {
	epoch string
	seq   uint64
	ring  []activityEntry
}

// recordLocked は確定したイベントを記録する。本文には検証済みチャットだけを渡す。
func (l *Lobby) recordLocked(kind string, s *session, match, text string, other *session) {
	a := &l.activity
	if a.ring == nil {
		a.ring = make([]activityEntry, activityCapacity)
	}
	a.seq++
	e := activityEntry{Seq: a.seq, At: time.Now().UnixMilli(), Kind: kind, Match: match, Text: text}
	if s != nil {
		e.Player, e.Name = s.playerID, s.name
	}
	if other != nil {
		e.Other, e.OtherName = other.playerID, other.name
	}
	a.ring[(a.seq-1)%activityCapacity] = e
}

// readActivityLine はワーカーが確定したイベントだけを受理し、投稿本文を制御行として扱わない。
func (w *processWorker) readActivityLine(f []string) {
	if len(f) < 5 || !identifier(f[4]) {
		return
	}
	e := Event{MatchID: f[2], Kind: f[3], MemberID: f[4]}
	switch e.Kind {
	case "KILL":
		if len(f) != 6 || !identifier(f[5]) {
			return
		}
		e.Detail = f[5]
	case "RESPAWN", "RING", "FORFEIT":
		if len(f) != 5 {
			return
		}
	case "CHAT":
		if len(f) != 6 || len(f[5]) > base64.RawStdEncoding.EncodedLen(TCP_MAX_CHAT) {
			return
		}
		b, err := base64.RawStdEncoding.Strict().DecodeString(f[5])
		if err != nil || !ValidTCPText(string(b), TCP_MAX_CHAT) {
			return
		}
		e.Detail = string(b)
	default:
		return
	}
	// 監視が追いつかない場合でも試合の制御応答を待たせない。
	select {
	case w.owner.events <- e:
	default:
	}
}

// recordBattleLocked は試合内の参加者IDをロビーの接続IDに戻し、別試合や古い参加権を除外する。
func (l *Lobby) recordBattleLocked(m *match, e Event) {
	p := m.members[e.MemberID]
	// BRの通信断中に起きたサーバー確定の死亡も、入場済みの同じ席に限って記録する。
	retained := m.mode == 5 && m.started
	if p == nil || p.session.member != e.MemberID || (!p.connected && !(retained && p.joined && (e.Kind == "RING" || e.Kind == "FORFEIT"))) {
		return
	}
	s := p.session
	switch e.Kind {
	case "KILL":
		victim := m.members[e.Detail]
		if victim == nil || victim.session.member != e.Detail || (!victim.connected && !(retained && victim.joined)) {
			return
		}
		l.recordLocked("kill", s, m.id, "", victim.session)
		l.recordLocked("death", victim.session, m.id, "", s)
	case "CHAT":
		l.recordLocked("battle_chat", s, m.id, e.Detail, nil)
	case "RESPAWN":
		l.recordLocked("respawn", s, m.id, "", nil)
	case "RING":
		l.recordLocked("ring_death", s, m.id, "", nil)
	case "FORFEIT":
		l.recordLocked("forfeit", s, m.id, "", nil)
	}
}

type activityPage struct {
	Epoch  string          `json:"epoch"`
	Events []activityEntry `json:"events"`
	More   bool            `json:"more"`
	Gap    bool            `json:"gap"`
}

// activitySince はロック内で最大128件をコピーし、JSON変換とネットワーク送信はロック外で行う。
func (l *Lobby) activitySince(after uint64) activityPage {
	l.mu.Lock()
	defer l.mu.Unlock()
	a := &l.activity
	if a.epoch == "" {
		a.epoch = strconv.FormatInt(time.Now().UnixNano(), 10)
	}
	floor := max(a.seq, uint64(activityCapacity)) - activityCapacity
	page := activityPage{Epoch: a.epoch, Gap: after != 0 && after < floor}
	if after > a.seq || after < floor {
		after = floor
	}
	end := min(a.seq, after+128)
	page.More = end < a.seq
	page.Events = make([]activityEntry, 0, end-after)
	for i := after; i < end; i++ {
		page.Events = append(page.Events, a.ring[i%activityCapacity])
	}
	return page
}

// handleActivity は認証済み管理APIで連番以降のイベントだけを返す。
func (a *AdminEndpoint) handleActivity(w http.ResponseWriter, r *http.Request) bool {
	raw, ok := strings.CutPrefix(r.URL.Path, "/v1/activity/")
	if !ok {
		return false
	}
	if r.Method != "GET" {
		adminFailure(w, 405, "GET required")
		return true
	}
	after, err := strconv.ParseUint(raw, 10, 53)
	if err != nil {
		adminFailure(w, 400, "invalid cursor")
		return true
	}
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	enc := json.NewEncoder(w)
	enc.SetEscapeHTML(false)
	_ = enc.Encode(a.lobby.activitySince(after))
	return true
}
