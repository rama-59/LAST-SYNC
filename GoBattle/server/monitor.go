// 接続状況や配送状態の管理画面向け情報を担当するファイル。

package server

import (
	"math"
	"sort"
	"time"

	"hkframework/battle/protocol"
)

// reliableProbe は往復時間計測のために記録した送信済み信頼配送1件。
type reliableProbe struct {
	sequence uint16    // 信頼配送の連番。
	sent     time.Time // 最初に送った時刻。
	retried  bool      // 再送したなら true（Karn の規則で計測から除外する）。
}

// reliableTimingはサーバーの単調時計と実送信したReliableのACKだけからRTTを求める。
// 再送した番号はKarnの規則で除外し、未知のACKや重複ACKをサンプルにしない。
type reliableTiming struct {
	pending     []reliableProbe // ACK 待ちの送信記録（最大32件）。
	rtt, jitter float64         // 往復時間とその揺らぎの平滑値（ms）。
	measured    time.Time       // 最後に計測した時刻（ゼロなら未計測）。
}

// sentBundleは実際に送信する束の番号を上限32件で記録する。
func (timing *reliableTiming) sentBundle(payload []byte, now time.Time) {
	entries, err := protocol.DecodeReliable(payload)
	if err != nil {
		return
	}
	for _, entry := range entries {
		found := false
		for i := range timing.pending {
			if timing.pending[i].sequence == entry.Sequence {
				timing.pending[i].retried = true
				found = true
				break
			}
		}
		if !found && len(timing.pending) < protocol.MaxReliableBacklog {
			timing.pending = append(timing.pending, reliableProbe{sequence: entry.Sequence, sent: now})
		}
	}
}

// acknowledgeは送信済み末尾までの累積確認を消費し、一要求から最大一標本だけ採用する。
func (timing *reliableTiming) acknowledge(ack uint16, now time.Time) bool {
	index := -1
	for i, probe := range timing.pending {
		if probe.sequence == ack {
			index = i
			break
		}
	}
	if index < 0 {
		return false // 送信記録にない番号（重複・古い・未知の ACK）は往復時間の計測に使わない。
	}
	probe := timing.pending[index]
	timing.pending = timing.pending[index+1:]
	if probe.retried || now.Before(probe.sent) {
		return true
	}
	sample := float64(now.Sub(probe.sent)) / float64(time.Millisecond)
	if sample > 5000 {
		return true
	}
	if timing.measured.IsZero() {
		timing.rtt = sample
	} else {
		timing.jitter += (math.Abs(sample-timing.rtt) - timing.jitter) / 4
		timing.rtt += (sample - timing.rtt) / 8
	}
	timing.measured = now
	return true
}

// monitoredClient は管理 API の clients 操作で返す接続1件分の情報。
type monitoredClient struct {
	ClientID      uint32   `json:"client_id"`       // クライアントID。
	PlayerID      string   `json:"player_id"`       // ロビー上のプレイヤーID。
	Name          string   `json:"name"`            // 表示名。
	Address       string   `json:"address"`         // 通信相手のアドレス。
	AddressSource string   `json:"address_source"`  // Address の取得元（udp-peer または unavailable）。
	ConnectedMS   int64    `json:"connected_ms"`    // 接続してからの経過時間（ms）。
	LastReceiveMS int64    `json:"last_receive_ms"` // 最後の受信からの経過時間（ms）。
	RTT           *float64 `json:"rtt_ms"`          // 往復時間（ms、未計測なら null）。
	Jitter        *float64 `json:"rtt_jitter_ms"`   // 往復時間の揺らぎ（ms、未計測なら null）。
	RTTAge        *int64   `json:"rtt_age_ms"`      // 往復時間を最後に計測してからの経過時間（ms、未計測なら null）。
	Confirmed     bool     `json:"confirmed"`       // 送信先が確定済みなら true。
}

// monitoredMatch は管理 API で返す試合の進行状況。
type monitoredMatch struct {
	Phase     string `json:"phase"`      // 試合の段階（waiting・countdown・running・finished）。
	ElapsedMS int64  `json:"elapsed_ms"` // 試合開始からの経過時間（ms、試合時間で頭打ち）。
	Capacity  int    `json:"capacity"`   // 試合の定員。
}

// clientMonitor は管理 API の clients 操作の応答。
type clientMonitor struct {
	InstanceID      string            `json:"instance_id"`      // ワーカーのインスタンスID。
	MatchID         string            `json:"match_id"`         // 試合ID。
	AppliedTick     uint32            `json:"applied_tick"`     // 応答時点のサーバーTick。
	ServerTimeMS    int64             `json:"server_time_ms"`   // ワーカー起動からの経過時間（ms）。
	ProtocolVersion int               `json:"protocol_version"` // サーバーのプロトコルバージョン。
	Match           monitoredMatch    `json:"match"`            // 試合の進行状況。
	Clients         []monitoredClient `json:"clients"`          // 接続中のクライアント一覧。
}

// ageMSは未設定時刻や時計の逆転を負の経過時間として公開しない。
func ageMS(now, then time.Time) int64 {
	if then.IsZero() || now.Before(then) {
		return 0
	}
	return now.Sub(then).Milliseconds()
}

// monitorClientsはゲームループの所有goroutineだけで値をコピーする。stateへ個別情報は加えない。
func (server *Server) monitorClients(now time.Time) clientMonitor {
	result := clientMonitor{InstanceID: server.admin.instance, MatchID: server.admission.matchID,
		AppliedTick: server.tick, ServerTimeMS: ageMS(now, server.clockOrigin), ProtocolVersion: int(server.protocolVersion()),
		Match: monitoredMatch{Phase: "waiting", Capacity: server.maxPlayers}, Clients: make([]monitoredClient, 0, len(server.sessions))}
	if server.admission.active {
		result.Match.Capacity = server.admission.capacity
	}
	if server.admission.countdown {
		result.Match.Phase = "countdown"
	}
	if server.started {
		result.Match.Phase = "running"
		elapsed := server.tick - server.startTick
		if duration := server.admission.mode.durationTicks(); elapsed > duration {
			elapsed = duration
		}
		result.Match.ElapsedMS = int64(elapsed) * 1000 / 60
	}
	if server.ended || server.admission.finished {
		result.Match.Phase = "finished"
	}
	for _, peer := range server.sessions {
		entry := monitoredClient{ClientID: peer.id, Name: peer.name, ConnectedMS: ageMS(now, peer.created),
			LastReceiveMS: ageMS(now, peer.lastReceive), Confirmed: peer.confirmed, AddressSource: "unavailable"}
		if server.managed {
			for _, member := range server.admission.members {
				if member.clientID == peer.id && !member.revoked {
					entry.PlayerID = member.id
					break
				}
			}
		} else {
			addresses := make([]string, 0, len(peer.addresses))
			for address := range peer.addresses {
				addresses = append(addresses, address)
			}
			sort.Strings(addresses)
			if len(addresses) > 0 {
				entry.Address = addresses[0]
				entry.AddressSource = "udp-peer"
			}
		}
		if !peer.timing.measured.IsZero() {
			rtt, jitter, age := peer.timing.rtt, peer.timing.jitter, ageMS(now, peer.timing.measured)
			entry.RTT, entry.Jitter, entry.RTTAge = &rtt, &jitter, &age
		}
		result.Clients = append(result.Clients, entry)
	}
	sort.Slice(result.Clients, func(i, j int) bool { return result.Clients[i].ClientID < result.Clients[j].ClientID })
	return result
}
