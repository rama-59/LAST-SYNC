// ロビーからの制御コマンドと試合状態の連携を検証するテスト。

package server

import (
	"bytes"
	"encoding/hex"
	"os"
	"strings"
	"testing"
	"time"

	"hkframework/battle/protocol"
)

func TestAdmissionRequiredAndReconnectPreservesPlayer(t *testing.T) {
	battle, client, address := testServer(t)
	var output bytes.Buffer
	battle.EnableLobby(nil, &output)
	data, err := os.ReadFile("../protocol/testdata/join.bin")
	if err != nil {
		t.Fatal(err)
	}
	join, err := protocol.DecodeJoin(data)
	if err != nil {
		t.Fatal(err)
	}
	now := time.Now()
	battle.handshake(address, data, now)
	if len(battle.sessions) != 0 {
		t.Fatal("unadmitted client accepted")
	}
	if !battle.handleControl("lobby-prepare match-1 1 2 60000 30000 15000") {
		t.Fatal("prepare")
	}
	token := hex.EncodeToString(join.UserID[:])
	if !battle.handleControl("lobby-admit person-1 " + token + " 1") {
		t.Fatal("admit")
	}
	if strings.Contains(output.String(), token) {
		t.Fatal("ticket leaked to output")
	}
	if err = battle.handshake(address, data, now); err != nil {
		t.Fatal(err)
	}
	answerAdmissionProbes(t, battle, client, address, now, [3]time.Duration{})
	readPacket(t, client)
	readPacket(t, client)
	battle.startMatch()
	battle.admission.started = true
	peer := battle.sessions[2]
	peer.state.Kills = 7
	peer.state.HP = 60
	position := peer.motion.Position
	objectID := peer.state.ObjectID
	battle.remove(peer)
	if battle.players[2] == nil {
		t.Fatal("canonical player discarded")
	}
	if err = battle.handshake(address, data, now.Add(time.Second)); err != nil {
		t.Fatal(err)
	}
	readPacket(t, client)
	readPacket(t, client)
	peer = battle.sessions[2]
	if peer == nil {
		t.Fatal("original client ID not restored")
	}
	if peer.state.HP != 60 {
		t.Fatal("HP reset on reconnect")
	}
	if peer.state.Kills != 7 {
		t.Fatal("score reset on reconnect")
	}
	if peer.motion.Position != position {
		t.Fatal("position reset on reconnect")
	}
	if peer.state.ObjectID != objectID {
		t.Fatal("object identity reset")
	}
	if !battle.handleControl("lobby-revoke person-1") {
		t.Fatal("revoke")
	}
	battle.handshake(address, data, now.Add(2*time.Second))
	if len(battle.sessions) != 0 {
		t.Fatal("revoked ticket accepted")
	}
	if !battle.handleControl("lobby-reset") {
		t.Fatal("reset")
	}
	if len(battle.players) != 0 {
		t.Fatal("retained player leaked into next match")
	}
	if !battle.handleControl("lobby-prepare match-2 1 2 60000 30000 15000") {
		t.Fatal("reuse")
	}
	if !strings.Contains(output.String(), "HKLOBBY RESET") {
		t.Fatal("reset ACK missing")
	}
}

func TestResultWaitsForFinalSnapshotAcknowledgement(t *testing.T) {
	battle := combatWorld(t)
	var output bytes.Buffer
	battle.EnableLobby(nil, &output)
	battle.admission = admission{active: true, started: true, matchID: "result", members: map[string]*member{"a": {id: "one", clientID: 2, joined: true, connected: true}}}
	battle.tick = matchTicks - 1
	now := time.Now()
	if err := battle.fixedUpdate(now); err != nil {
		t.Fatal(err)
	}
	battle.updateLobby(now.Add(time.Millisecond))
	if strings.Contains(output.String(), "RESULT") {
		t.Fatal("released before final ACK")
	}
	for _, peer := range battle.sessions {
		data, _ := peer.reliable.Bundle()
		entries, _ := protocol.DecodeReliable(data)
		for _, entry := range entries {
			peer.reliable.OnAck(entry.Sequence)
		}
	}
	battle.updateLobby(now.Add(2 * time.Millisecond))
	if !strings.Contains(output.String(), "HKLOBBY RESULT result 2:0:0:1") {
		t.Fatal("result missing", output.String())
	}
	before := output.Len()
	battle.updateLobby(now.Add(3 * time.Millisecond))
	if output.Len() != before {
		t.Fatal("duplicate result")
	}
}

func TestResultWaitsForUnqueuedFinalSnapshotPages(t *testing.T) {
	battle, ids := interestFixture(1)
	var output bytes.Buffer
	battle.EnableLobby(nil, &output)
	battle.admission = admission{active: true, started: true, matchID: "split-result"}
	battle.ended, battle.finalSent = true, true
	peer := battle.sessions[2]
	peer.quantized.finalPayloads = [][]byte{{1}}
	now := time.Now()

	// 既に登録したページのACKが揃っても、未登録ページの配送前に試合を解放しない。
	battle.updateLobby(now)
	if output.Len() != 0 {
		t.Fatal("released before final pages were queued")
	}
	if err := battle.flushFinalSnapshots(ids, now); err != nil {
		t.Fatal(err)
	}
	battle.updateLobby(now.Add(time.Millisecond))
	if output.Len() != 0 {
		t.Fatal("released before queued final page was acknowledged")
	}
	peer.reliable.OnAck(1)
	battle.updateLobby(now.Add(2 * time.Millisecond))
	if !strings.Contains(output.String(), "HKLOBBY RESULT split-result") {
		t.Fatal("final pages acknowledged but result not released")
	}
}
