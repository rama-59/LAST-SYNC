// 死亡中の観戦先を正式な戦闘状態と接続状態から選ぶ。
package server

// spectatorTarget は本人の位置・HP を変えずに観戦先を解決する。BR の連鎖は循環を検出して打ち切る。
func (server *Server) spectatorTarget(peer *session) *session {
	if server.admission.mode != battleRoyale || peer.state.LifeState == 0 {
		peer.spectatorTargetID = 0
		return nil
	}
	id := peer.spectatorTargetID
	if id == 0 {
		id = peer.killerID
	}
	seen := map[uint32]bool{peer.id: true}
	for id != 0 && !seen[id] {
		seen[id] = true
		target := server.players[id]
		if target == nil {
			break
		}
		if target.state.LifeState == 0 && ((server.sessions[id] == target && !target.deliveryFailed) ||
			(server.sessions[id] == nil && server.liveRoyaleBody(target))) {
			peer.spectatorTargetID = id
			return target
		}
		id = target.killerID
	}
	peer.spectatorTargetID = 0
	// マップの列挙順に依存せず、生存中かつ接続中の最小 ID に固定する。
	var selected *session
	for id, target := range server.sessions {
		if id != peer.id && target.state.LifeState == 0 && !target.deliveryFailed && (selected == nil || id < selected.id) {
			selected = target
		}
	}
	// 接続中の生存者がいなければ、場に残っている通信断中の生存者を観戦する。
	if selected == nil && len(server.players) > len(server.sessions) {
		for id, target := range server.players {
			if server.sessions[id] == nil && server.liveRoyaleBody(target) && (selected == nil || id < selected.id) {
				selected = target
			}
		}
	}
	if selected != nil {
		peer.spectatorTargetID = selected.id
	}
	return selected
}
