package server

import "encoding/base64"

// emitActivity はロビー管理下の試合で、参加券を含めずに確定した操作を管理経路へ通知する。
func (server *Server) emitActivity(kind string, id, other uint32, chat []byte) {
	if !server.managed || server.controlOutput == nil {
		return
	}
	m := server.admission.findClient(id)
	// BRでは切断中も本人の体が試合に残る。確定した脱落は接続状態と独立して通知する。
	retained := server.admission.mode == battleRoyale && server.started
	if m == nil || (!m.connected && !(retained && m.joined && (kind == "RING" || kind == "FORFEIT"))) {
		return
	}
	switch kind {
	case "KILL":
		victim := server.admission.findClient(other)
		if victim != nil && (victim.connected || (retained && victim.joined)) {
			server.emit("ACTIVITY", server.admission.matchID, kind, m.id, victim.id)
		}
	case "CHAT":
		server.emit("ACTIVITY", server.admission.matchID, kind, m.id, base64.RawStdEncoding.EncodeToString(chat))
	case "RESPAWN", "RING", "FORFEIT":
		server.emit("ACTIVITY", server.admission.matchID, kind, m.id)
	}
}
