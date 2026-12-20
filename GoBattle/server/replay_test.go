// リプレイの状態保持、配布境界と終了通知順序を検証する。
package server

import (
	"bytes"
	"crypto/sha256"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"math"
	"net/http/httptest"
	"os"
	"strings"
	"testing"
	"time"

	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
)

// replayTestServer は元マップ付きの管理試合に、互いに離れた二人を用意する。
func replayTestServer(t *testing.T) *Server {
	t.Helper()
	data, err := os.ReadFile("testdata/Combat.hkmap")
	if err != nil {
		t.Fatal(err)
	}
	world, err := simulation.ParseMap(data)
	if err != nil {
		t.Fatal(err)
	}
	server, err := New(world, simulation.DefaultBody(), 100, 0, DefaultSettings())
	if err != nil {
		t.Fatal(err)
	}
	if err = server.SetMapSource(data, simulation.DefaultBody()); err != nil {
		t.Fatal(err)
	}
	server.EnableLobby(nil, &bytes.Buffer{})
	server.admission = admission{active: true, started: true, hasFirst: true, matchID: "replay-match", members: map[string]*member{
		"secret-a": {id: "member-a", clientID: 2, joined: true, connected: true},
		"secret-b": {id: "member-b", clientID: 3, joined: true, connected: true},
	}}
	for id := uint32(2); id <= 3; id++ {
		peer := &session{id: id, name: "player", spawnEpoch: 1,
			state:  protocol.PlayerState{ClientID: id, ObjectID: id + 100, HP: 100, Ammo: 30},
			motion: simulation.Motion{Position: simulation.Vec3{float32(id) * 1000, 2, 3}}}
		server.players[id], server.sessions[id] = peer, peer
	}
	server.startMatch()
	return server
}

// TestReplayWholeWorldAndImmutableTransfer はAOI外の選手・切断状態・元マップと最終状態を保存する。
func TestReplayWholeWorldAndImmutableTransfer(t *testing.T) {
	server := replayTestServer(t)
	if server.replayTransfer(adminCommand{operation: "replay-manifest"}).code != 404 {
		t.Fatal("active replay served")
	}
	server.tick = 6
	server.players[3].motion.Position[0] = 3100
	server.players[3].state.HP = 65
	server.players[3].state.Yaw = 123
	server.players[3].state.Pitch = -12
	server.recordReplayShot(protocol.Trace{ShooterID: 3, Origin: [3]float32{1, 2, 3}, Endpoint: [3]float32{4, 5, 6}})
	delete(server.sessions, 3)
	server.captureReplay(false)
	server.tick = 7
	server.ended = true
	server.players[2].state.Winner = true
	server.finishReplay()
	manifest := server.replayTransfer(adminCommand{operation: "replay-manifest"}).replay.Manifest
	if !manifest.Metadata.Completed || manifest.Metadata.DurationTicks != 7 || len(manifest.Metadata.Players) != 2 {
		t.Fatal("metadata")
	}
	var received []byte
	for offset := 0; offset < manifest.Size; offset += replayChunkBytes {
		result := server.replayTransfer(adminCommand{operation: "replay-chunk", offset: offset})
		if result.code != 200 || len(result.replay.Data) > replayChunkBytes {
			t.Fatal("chunk")
		}
		received = append(received, result.replay.Data...)
	}
	hash := sha256.Sum256(received)
	if hex.EncodeToString(hash[:]) != manifest.SHA256 || string(received[:8]) != "HKRPLY01" || binary.LittleEndian.Uint32(received[8:]) != 2 {
		t.Fatal("file integrity")
	}
	metadataSize := int(binary.LittleEndian.Uint32(received[12:]))
	mapSize := int(binary.LittleEndian.Uint32(received[16:]))
	if binary.LittleEndian.Uint32(received[20:]) != 3 {
		t.Fatal("initial, sampled and final frames missing")
	}
	var metadata replayMetadata
	if json.Unmarshal(received[24:24+metadataSize], &metadata) != nil || metadata.Players[1].MemberID != "member-b" {
		t.Fatal("metadata decode")
	}
	if bytes.Contains(received, []byte("secret-")) {
		t.Fatal("admission credential leaked")
	}
	if !bytes.Equal(received[24+metadataSize:24+metadataSize+mapSize], server.mapSource) {
		t.Fatal("original map missing")
	}
	frames := received[24+metadataSize+mapSize:]
	if binary.LittleEndian.Uint32(frames[4:]) != 2 {
		t.Fatal("distant player omitted")
	}
	second := frames[32+2*replayPlayerBytes:]
	if binary.LittleEndian.Uint32(second) != 6 {
		t.Fatal("sample clock")
	}
	player := second[8+replayPlayerBytes:]
	if binary.LittleEndian.Uint32(player) != 3 || math.Float32frombits(binary.LittleEndian.Uint32(player[8:])) != 3100 || binary.LittleEndian.Uint16(player[28:]) != 65 {
		t.Fatal("state not captured")
	}
	if player[37]&(1<<4) != 0 || player[37]&(1<<5) == 0 {
		t.Fatal("disconnection or shot flag lost")
	}
	server.players[3].state.HP = 1
	server.tick = 99
	server.finishReplay()
	if !bytes.Equal(received, server.replay.data) {
		t.Fatal("final replay changed")
	}
	for _, offset := range []int{-1, 1, manifest.Size, maxReplayBytes} {
		if server.replayTransfer(adminCommand{operation: "replay-chunk", offset: offset}).code != 400 {
			t.Fatal("invalid offset accepted", offset)
		}
	}
	if !server.handleControl("lobby-reset") || server.replay != nil {
		t.Fatal("recording survived reset")
	}
}

// TestReplaySameTickFinalStateShotsAndLateRoster は同Tick終了と再入場者を一つの確定フレームへ反映する。
func TestReplaySameTickFinalStateShotsAndLateRoster(t *testing.T) {
	server := replayTestServer(t)
	server.tick = 6
	server.recordReplayShot(protocol.Trace{ShooterID: 2, Origin: [3]float32{1, 2, 3}, Endpoint: [3]float32{4, 5, 6}})
	server.captureReplay(false)
	late := &session{id: 9, name: "late", state: protocol.PlayerState{ClientID: 9, ObjectID: 109, HP: 50}, spawnEpoch: 1}
	server.players[9], server.sessions[9] = late, late
	server.admission.members["secret-late"] = &member{id: "member-late", clientID: 9, joined: true, connected: true}
	server.players[2].state.Winner = true
	server.players[3].state.HP = 0
	server.players[3].state.LifeState = 1
	server.recordReplayShot(protocol.Trace{ShooterID: 3, Origin: [3]float32{7, 8, 9}, Endpoint: [3]float32{10, 11, 12}})
	server.ended = true
	server.finishReplay()
	if server.replay.frameCount != 2 || len(server.replay.metadata.Players) != 3 || server.replay.metadata.Players[2].MemberID != "member-late" {
		t.Fatal("same tick frame duplicated or late roster missing")
	}
	data := server.replay.data
	frame := data[24+int(binary.LittleEndian.Uint32(data[12:]))+int(binary.LittleEndian.Uint32(data[16:]))+32+2*replayPlayerBytes:]
	if binary.LittleEndian.Uint32(frame[4:]) != 3 || frame[8+37]&(1<<3) == 0 || frame[8+replayPlayerBytes+36] != 1 {
		t.Fatal("same tick final state omitted")
	}
	shots := frame[8+3*replayPlayerBytes:]
	if binary.LittleEndian.Uint32(shots) != 2 {
		t.Fatal("same tick shots lost")
	}
	for index, shooter := range []uint32{2, 3} {
		shot := shots[4+32*index:]
		if binary.LittleEndian.Uint32(shot) != 6 || binary.LittleEndian.Uint32(shot[4:]) != shooter || math.Float32frombits(binary.LittleEndian.Uint32(shot[8:])) != float32(1+6*index) || math.Float32frombits(binary.LittleEndian.Uint32(shot[28:])) != float32(6+6*index) {
			t.Fatal("shot segment encoding")
		}
	}
	if binary.LittleEndian.Uint32(shots[4+64:]) != 0 {
		t.Fatal("non-BR ring enabled")
	}
}

// TestReplayBattleRoyaleRing は正式ルールと同じ中心・半径を保存する。
func TestReplayBattleRoyaleRing(t *testing.T) {
	server := replayTestServer(t)
	server.admission.mode = battleRoyale
	server.admission.ringFinal = simulation.Vec3{120, 4, -60}
	server.tick = ringWaitTicks + ringShrinkTicks/2
	server.ended = true
	server.finishReplay()
	data := server.replay.data
	ring := data[len(data)-20:]
	if binary.LittleEndian.Uint32(ring) != 1 {
		t.Fatal("BR ring missing")
	}
	center := server.ringCenter(server.tick - server.startTick)
	for index, value := range []float32{center[0], center[1], center[2], ringRadius(server.tick - server.startTick)} {
		if math.Float32frombits(binary.LittleEndian.Uint32(ring[4+index*4:])) != value {
			t.Fatal("ring differs from rules", index)
		}
	}
}

// TestReplayReadyBeforeResultAndCancellation はロビーの取得開始時に確定済みであることを検証する。
func TestReplayReadyBeforeResultAndCancellation(t *testing.T) {
	for _, completed := range []bool{true, false} {
		server := replayTestServer(t)
		server.tick = 12
		server.sessions = map[uint32]*session{}
		now := time.Now()
		server.ended = completed
		if completed {
			server.resultAt = now.Add(-6 * time.Second)
		} else {
			for _, member := range server.admission.members {
				member.connected = false
			}
			server.admission.emptyGrace = true
			server.admission.emptyAt = 0
			server.clockOrigin = now.Add(-61 * time.Second)
		}
		server.updateLobby(now)
		if !server.admission.finished || server.replay == nil || server.replay.data == nil {
			t.Fatal("notification preceded finalization", completed)
		}
		if server.replay.metadata.Completed != completed {
			t.Fatal("completion status")
		}
	}
}

// TestReplayRequestBounds は巨大・未整列・非正規な位置と書込み要求を拒否する。
func TestReplayRequestBounds(t *testing.T) {
	for _, path := range []string{"/v1/replay/chunk/-1", "/v1/replay/chunk/1", "/v1/replay/chunk/00", "/v1/replay/chunk/67108864", "/v1/replay/manifest?x=1", "/v1/replay/other"} {
		command := adminCommand{}
		if _, ok := parseReplayCommand(httptest.NewRequest("GET", path, nil), &command); ok {
			t.Fatal("invalid path accepted", path)
		}
	}
	for _, path := range []string{"/v1/replay/manifest", "/v1/replay/chunk/0", "/v1/replay/chunk/65536"} {
		command := adminCommand{}
		if _, ok := parseReplayCommand(httptest.NewRequest("GET", path, nil), &command); !ok {
			t.Fatal("valid path rejected", path)
		}
		if _, ok := parseReplayCommand(httptest.NewRequest("POST", path, nil), &command); ok {
			t.Fatal("write accepted")
		}
	}
}

// TestReplayControlDownload は実運用のSSH制御経路で録画本文を配布できることを確認する。
func TestReplayControlDownload(t *testing.T) {
	server := replayTestServer(t)
	server.tick = 6
	server.ended = true
	server.finishReplay()
	output := server.controlOutput.(*bytes.Buffer)
	for _, path := range []string{"/v1/replay/manifest", "/v1/replay/chunk/0"} {
		output.Reset()
		request, err := json.Marshal(struct{ Method, Path string }{"GET", path})
		if err != nil {
			t.Fatal(err)
		}
		if !server.handleControl("lobby-admin " + strings.Repeat("a", 32) + " " + base64.RawStdEncoding.EncodeToString(request)) {
			t.Fatal("control rejected")
		}
		fields := strings.Fields(output.String())
		if len(fields) != 5 || fields[3] != "200" {
			t.Fatal("control reply", output.String())
		}
		body, err := base64.RawStdEncoding.DecodeString(fields[4])
		if err != nil {
			t.Fatal(err)
		}
		var reply replayTransferReply
		if err = json.Unmarshal(body, &reply); err != nil || reply.MatchID != "replay-match" {
			t.Fatal("replay reply", err)
		}
		if path == "/v1/replay/manifest" && (reply.Manifest == nil || reply.Manifest.Size != len(server.replay.data)) {
			t.Fatal("manifest omitted")
		}
		if path == "/v1/replay/chunk/0" && !bytes.Equal(reply.Data, server.replay.data) {
			t.Fatal("replay bytes differ")
		}
	}
}
