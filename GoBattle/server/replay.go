// 試合全体の正式状態を記録し、終了後にロビーへ配布する処理。
package server

import (
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"math"
	"net/http"
	"strconv"
	"strings"
	"time"

	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
)

const maxReplayBytes = 64 * 1024 * 1024
const replayChunkBytes = 65536
const replayIntervalTicks = 6
const replayPlayerBytes = 48

// replayPlayer は秘密の参加券を含まない表示・参加者対応情報。
type replayPlayer struct {
	ClientID uint32 `json:"client_id"`
	Name     string `json:"name"`
	MemberID string `json:"member_id"`
	Team     byte   `json:"team"`
}

// replayMetadata は保存日時、マップ、参加者と再生時計の定義。
type replayMetadata struct {
	MatchID             string         `json:"match_id"`
	MapName             string         `json:"map_name"`
	Mode                byte           `json:"mode"`
	StartedAt           string         `json:"started_at"`
	TicksPerSecond      uint32         `json:"ticks_per_second"`
	SampleIntervalTicks uint32         `json:"sample_interval_ticks"`
	DurationTicks       uint32         `json:"duration_ticks"`
	Completed           bool           `json:"completed"`
	Players             []replayPlayer `json:"players"`
}

// replayRecording はゲームループだけが所有する録画と確定済み配布データ。
type replayRecording struct {
	metadata        replayMetadata
	frames          []byte
	frameCount      uint32
	lastTick        uint32
	knownPlayers    map[uint32]bool
	shots           []replayShot
	lastFrameShots  []replayShot
	lastFrameOffset int
	data            []byte
	hash            string
	failed          bool
}

// replayShot は巻き戻し判定後の射線と、サーバーが発射を受理した相対Tick。
type replayShot struct {
	elapsedTick uint32
	shooterID   uint32
	origin      [3]float32
	endpoint    [3]float32
}

// replayManifest はロビーが保存前にサイズと完全性を検証するための情報。
type replayManifest struct {
	Size      int            `json:"size"`
	SHA256    string         `json:"sha256"`
	ChunkSize int            `json:"chunk_size"`
	Metadata  replayMetadata `json:"metadata"`
}

// replayTransferReply は固定された録画ファイルの目録または一部分を返す。
type replayTransferReply struct {
	MatchID  string          `json:"match_id"`
	Manifest *replayManifest `json:"manifest,omitempty"`
	Offset   int             `json:"offset"`
	Data     []byte          `json:"data,omitempty"`
}

// beginReplay は開始時の正確なマップと全参加者を使って録画を開始する。
func (server *Server) beginReplay() {
	server.replay = nil
	if !server.managed || !server.admission.active || len(server.mapSource) == 0 {
		return
	}
	server.replay = &replayRecording{metadata: replayMetadata{
		MatchID: server.admission.matchID, MapName: server.mapManifest.Name,
		Mode: byte(server.admission.mode), StartedAt: time.Now().UTC().Format(time.RFC3339),
		TicksPerSecond: protocol.TicksPerSecond, SampleIntervalTicks: replayIntervalTicks,
	}, knownPlayers: make(map[uint32]bool)}
	server.captureReplay(true)
}

// recordReplayShot は全プレイヤーへの配信選別前に確定した射線を記録する。
func (server *Server) recordReplayShot(trace protocol.Trace) {
	recording := server.replay
	if recording == nil || recording.failed || recording.data != nil {
		return
	}
	// 100人が6Tick内に1発ずつ撃つ通常上限を超える場合も有限に保つ。
	if len(recording.shots) >= 1024 {
		recording.failed = true
		recording.frames = nil
		recording.shots = nil
		return
	}
	recording.shots = append(recording.shots, replayShot{server.tick - server.startTick, trace.ShooterID, trace.Origin, trace.Endpoint})
}

// appendReplayFloat はIEEE754単精度をlittle endianで保存する。
func appendReplayFloat(data []byte, value float32) []byte {
	return binary.LittleEndian.AppendUint32(data, math.Float32bits(value))
}

// captureReplay はAOIによる絞込み前の全員を10Hzで記録する。
func (server *Server) captureReplay(force bool) {
	recording := server.replay
	if recording == nil || recording.failed || recording.data != nil {
		return
	}
	elapsed := server.tick - server.startTick
	if !force && recording.frameCount != 0 && (elapsed == recording.lastTick || elapsed%replayIntervalTicks != 0) {
		return
	}
	shots := recording.shots
	if recording.frameCount != 0 && elapsed == recording.lastTick {
		// 同Tickで終了・切断が確定した場合は末尾を置換し、記録済みの射線も維持する。
		recording.frames = recording.frames[:recording.lastFrameOffset]
		recording.frameCount--
		shots = append(append([]replayShot(nil), recording.lastFrameShots...), shots...)
	}
	ids := server.sortedPlayerIDs()
	// マップと最大参加者目録用に1MiB残し、異常に長い試合でメモリを増やし続けない。
	if len(recording.frames)+32+len(ids)*replayPlayerBytes+len(shots)*32 > maxReplayBytes-1024*1024 {
		recording.failed = true
		recording.frames = nil
		server.diagnostics.Printf("[Replay] recording exceeded size limit for match %s", recording.metadata.MatchID)
		return
	}
	recording.lastFrameOffset = len(recording.frames)
	fired := make(map[uint32]bool, len(shots))
	for _, shot := range shots {
		fired[shot.shooterID] = true
	}
	data := binary.LittleEndian.AppendUint32(recording.frames, elapsed)
	data = binary.LittleEndian.AppendUint32(data, uint32(len(ids)))
	for _, id := range ids {
		peer := server.players[id]
		if !recording.knownPlayers[id] {
			memberID := ""
			if member := server.admission.findClient(id); member != nil {
				memberID = member.id
			}
			recording.metadata.Players = append(recording.metadata.Players, replayPlayer{ClientID: id, Name: peer.name, MemberID: memberID, Team: peer.team})
			recording.knownPlayers[id] = true
		}
		state := server.playerSnapshot(peer)
		data = binary.LittleEndian.AppendUint32(data, id)
		data = binary.LittleEndian.AppendUint32(data, state.ObjectID)
		for _, value := range state.Position {
			data = appendReplayFloat(data, value)
		}
		data = appendReplayFloat(data, state.Yaw)
		data = appendReplayFloat(data, state.Pitch)
		for _, value := range []uint16{state.HP, state.Ammo, state.Kills, state.Deaths} {
			data = binary.LittleEndian.AppendUint16(data, value)
		}
		flags := byte(0)
		for bit, enabled := range []bool{state.Reloading, state.Aiming, state.Grounded, state.Winner, server.sessions[id] != nil, fired[id], state.Crouching, state.Sprinting} {
			if enabled {
				flags |= 1 << bit
			}
		}
		data = append(data, state.LifeState, flags, peer.team, state.CrouchStep+1)
		data = binary.LittleEndian.AppendUint32(data, peer.damageDealt)
		data = binary.LittleEndian.AppendUint32(data, peer.spawnEpoch)
	}
	data = binary.LittleEndian.AppendUint32(data, uint32(len(shots)))
	for _, shot := range shots {
		data = binary.LittleEndian.AppendUint32(data, shot.elapsedTick)
		data = binary.LittleEndian.AppendUint32(data, shot.shooterID)
		for _, value := range shot.origin {
			data = appendReplayFloat(data, value)
		}
		for _, value := range shot.endpoint {
			data = appendReplayFloat(data, value)
		}
	}
	ringEnabled := uint32(0)
	var center simulation.Vec3
	var radius float32
	if server.admission.mode == battleRoyale {
		ringEnabled = 1
		center, radius = server.ringCenter(elapsed), ringRadius(elapsed)
	}
	data = binary.LittleEndian.AppendUint32(data, ringEnabled)
	for _, value := range center {
		data = appendReplayFloat(data, value)
	}
	data = appendReplayFloat(data, radius)
	recording.frames = data
	recording.frameCount++
	recording.lastTick = elapsed
	recording.lastFrameShots = shots
	recording.shots = nil
}

// finishReplay はRESULT/CANCEL通知前にファイルとハッシュを一度だけ確定する。
func (server *Server) finishReplay() {
	recording := server.replay
	if recording == nil || recording.failed || recording.data != nil {
		return
	}
	server.captureReplay(true)
	if recording.failed {
		return
	}
	recording.metadata.DurationTicks = recording.lastTick
	recording.metadata.Completed = server.ended
	metadata, err := json.Marshal(recording.metadata)
	if err != nil || 24+len(metadata)+len(server.mapSource)+len(recording.frames) > maxReplayBytes {
		recording.failed = true
		recording.frames = nil
		return
	}
	data := make([]byte, 0, 24+len(metadata)+len(server.mapSource)+len(recording.frames))
	data = append(data, "HKRPLY01"...)
	for _, value := range []uint32{2, uint32(len(metadata)), uint32(len(server.mapSource)), recording.frameCount} {
		data = binary.LittleEndian.AppendUint32(data, value)
	}
	data = append(data, metadata...)
	data = append(data, server.mapSource...)
	data = append(data, recording.frames...)
	recording.data = data
	recording.frames = nil
	hash := sha256.Sum256(data)
	recording.hash = hex.EncodeToString(hash[:])
}

// parseReplayCommand は正規のGETと整列した断片位置だけを受け付ける。
func parseReplayCommand(r *http.Request, command *adminCommand) (adminResult, bool) {
	if r.Method != http.MethodGet || r.URL.RawQuery != "" || r.URL.ForceQuery {
		return adminError(400, "invalid replay request"), false
	}
	if r.URL.Path == "/v1/replay/manifest" {
		command.operation = "replay-manifest"
		return adminResult{}, true
	}
	if strings.HasPrefix(r.URL.Path, "/v1/replay/chunk/") {
		value := strings.TrimPrefix(r.URL.Path, "/v1/replay/chunk/")
		offset, err := strconv.Atoi(value)
		if err == nil && offset >= 0 && offset < maxReplayBytes && offset%replayChunkBytes == 0 && strconv.Itoa(offset) == value {
			command.operation, command.offset = "replay-chunk", offset
			return adminResult{}, true
		}
	}
	return adminError(400, "invalid replay offset"), false
}

// replayTransfer は終了済み試合の固定バイト列を上限付きで返す。
func (server *Server) replayTransfer(command adminCommand) adminResult {
	recording := server.replay
	if recording == nil || recording.data == nil {
		return adminError(404, "replay unavailable")
	}
	reply := &replayTransferReply{MatchID: recording.metadata.MatchID}
	if command.operation == "replay-manifest" {
		reply.Manifest = &replayManifest{Size: len(recording.data), SHA256: recording.hash, ChunkSize: replayChunkBytes, Metadata: recording.metadata}
	} else {
		if command.offset < 0 || command.offset >= len(recording.data) || command.offset%replayChunkBytes != 0 {
			return adminError(400, "invalid replay offset")
		}
		end := min(command.offset+replayChunkBytes, len(recording.data))
		reply.Offset, reply.Data = command.offset, recording.data[command.offset:end]
	}
	return adminResult{code: 200, replay: reply}
}
