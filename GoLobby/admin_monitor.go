// ロビーの接続状況を管理画面向けに集計する処理を担当するファイル。

package lobby

import "encoding/json"

// Bounded end-to-end response size, including escaped names and joined IPv6 addresses.
const adminMonitorMaxBytes = 256 * 1024

// adminMonitorMaxClients は管理モニターの応答に含める接続数の上限。
const adminMonitorMaxClients = 100

// joinClientAddressesはworkerの参加者IDを同じ試合のロビー記録に照合する。
// workerが見るリレーIPは捨て、別試合・未知の参加者のIPを返さない。
func (l *Lobby) joinClientAddresses(matchID string, body []byte) ([]byte, bool) {
	if len(body) > adminMonitorMaxBytes {
		return nil, false // ワーカーの応答が大きすぎる。
	}
	var monitor map[string]json.RawMessage
	if json.Unmarshal(body, &monitor) != nil {
		return nil, false // ワーカーの応答が JSON として読めない。
	}
	var workerMatch string
	var clients []map[string]json.RawMessage
	if json.Unmarshal(monitor["match_id"], &workerMatch) != nil || workerMatch != matchID {
		return nil, false // 別の試合の応答（試合が入れ替わった）。
	}
	if json.Unmarshal(monitor["clients"], &clients) != nil || clients == nil || len(clients) > adminMonitorMaxClients {
		return nil, false // 接続一覧が読めない、または多すぎる。
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	match := l.matches[matchID]
	if match == nil {
		return nil, false // 試合がもうロビーにない。
	}
	seen := make(map[string]bool)
	for _, client := range clients {
		var playerID string
		if json.Unmarshal(client["player_id"], &playerID) != nil || playerID == "" || seen[playerID] {
			return nil, false // プレイヤーIDが空・重複・読めない。
		}
		seen[playerID] = true
		member := match.members[playerID]
		if member == nil || member.session == nil {
			return nil, false // この試合の参加者として知らないプレイヤー（IP を返さない）。
		}
		client["address"], _ = json.Marshal(member.session.address)
		source := member.session.addressSource
		if source == "" {
			source = "unavailable"
		}
		client["address_source"], _ = json.Marshal(source)
		client["vm_id"], _ = json.Marshal(workerVMID(match.worker))
	}
	monitor["clients"], _ = json.Marshal(clients)
	monitor["vm_id"], _ = json.Marshal(workerVMID(match.worker))
	result, err := json.Marshal(monitor)
	return result, err == nil && len(result) <= adminMonitorMaxBytes
}

// monitorOverviewはロビーの所有mutex内で人数と試合数だけをコピーする。
func (l *Lobby) monitorOverview() map[string]int {
	l.mu.Lock()
	defer l.mu.Unlock()
	connected := 0
	for _, session := range l.sessions {
		if session.isTCP && session.peer != nil {
			connected++
		}
	}
	return map[string]int{"lobby_clients": connected, "active_matches": len(l.matches), "max_matches": l.cfg.MaxMatches}
}
