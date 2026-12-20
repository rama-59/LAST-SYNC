package server

import (
	"bytes"
	"testing"
)

// TestActivityOutput は管理ワーカーが入場券を出さず、本文を1行に閉じ込めることを確認する。
func TestActivityOutput(t *testing.T) {
	var b bytes.Buffer
	s := &Server{}
	s.EnableLobby(nil, &b)
	s.admission.matchID = "game"
	s.admission.members = map[string]*member{"secretA": {id: "a", connected: true, clientID: 2}, "secretB": {id: "b", connected: true, clientID: 3}}
	s.emitActivity("KILL", 2, 3, nil)
	s.emitActivity("RESPAWN", 3, 0, nil)
	s.emitActivity("CHAT", 3, 0, []byte("hi there"))
	s.emitActivity("RESPAWN", 4, 0, nil)
	if b.String() != "HKLOBBY ACTIVITY game KILL a b\nHKLOBBY ACTIVITY game RESPAWN b\nHKLOBBY ACTIVITY game CHAT b aGkgdGhlcmU\n" {
		t.Fatal(b.String())
	}
	b.Reset()
	s.started = true
	s.admission.mode = battleRoyale
	victim := s.admission.members["secretB"]
	victim.connected, victim.joined = false, true
	s.emitActivity("KILL", 2, 3, nil)
	s.emitActivity("RING", 3, 0, nil)
	s.emitActivity("CHAT", 3, 0, []byte("offline"))
	if b.String() != "HKLOBBY ACTIVITY game KILL a b\nHKLOBBY ACTIVITY game RING b\n" {
		t.Fatal(b.String())
	}
}
