// 試合ルール、開始、リスポーンと状態生成を担当するファイル。

package server

import (
	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
	"math"
)

// matchTicks は試合時間（Tick）。
const matchTicks = protocol.MatchDurationTicks

// startMatch は試合時計・戦績・入力世代を切り替える。待機中の入力を開始後に実行しない。
func (server *Server) startMatch() {
	server.metricEvent("match_started", 0)
	server.started = true
	server.ended = false
	server.startTick = server.tick
	server.epoch++
	if server.admission.mode != 0 {
		// 予告中に離脱し、補充された古い席の券は試合開始後に再利用させない。
		for _, member := range server.admission.members {
			if !member.connected {
				member.revoked = true
			}
		}
		server.placeMatchPlayers()
	}
	for _, peer := range server.players {
		peer.combatEvents = nil
		if peer.quantized != nil {
			if peer.quantized.delta != nil {
				stream := peer.quantized.delta.StreamID
				*peer.quantized.delta = snapshotSender{}
				peer.quantized.delta.StreamID = stream
				peer.quantized.delta.Epoch = server.epoch
			}
		}
		peer.state.Kills = 0
		peer.damageDealt, peer.killerID, peer.spectatorTargetID = 0, 0, 0
		peer.state.Deaths = 0
		peer.state.Winner = false
		peer.state.Ammo = magazineSize
		peer.state.Reloading = false
		peer.state.Aiming = false
		peer.state.CrouchStep = 0
		peer.state.Crouching, peer.state.Sprinting = false, false
		peer.reloadAt = 0
		peer.nextFire = server.tick
		peer.pending = pendingInput{}
		peer.lastApplied = protocol.Command{}
		peer.hasApplied = false
	}
	server.beginReplay()
}

// remainingTicks は選択された試合の制限時間に基づく残量を返す。待機中は全量、終了後は 0 を返す。
func (server *Server) remainingTicks() uint32 {
	if server.ended {
		return 0
	}
	duration := server.admission.mode.durationTicks()
	if !server.started {
		return duration
	}
	elapsed := server.tick - server.startTick
	if elapsed >= duration {
		return 0
	}
	return duration - elapsed
}

// updateRules は復活期限と終了 Tick を判定する。終了時は同点の最大キル全員を勝者とする。
func (server *Server) updateRules(ids []uint32) {
	if server.admission.mode == battleRoyale {
		if server.started && !server.ended {
			server.updateBattleRoyale(ids)
		}
		return
	}
	for _, id := range ids {
		peer := server.players[id]
		if peer.state.LifeState != 1 {
			continue
		}
		if peer.respawnAt == 0 {
			continue
		}
		if server.tick < peer.respawnAt {
			continue
		}
		spawn := server.respawnPoint(id)
		server.metricEvent("respawn", id)
		server.emitActivity("RESPAWN", id, 0, nil)
		peer.motion = simulation.Motion{Position: spawn.Position}
		peer.state.CrouchStep = 0
		peer.state.Crouching, peer.state.Sprinting = false, false
		peer.state.HP = 100
		peer.state.LifeState = 0
		peer.respawnAt = 0
		peer.killerID, peer.spectatorTargetID = 0, 0
		peer.state.Ammo = magazineSize
		peer.state.Reloading = false
		peer.state.Aiming = false
		peer.reloadAt = 0
		peer.nextFire = server.tick
		peer.state.Yaw = spawn.RotationDegrees[1]
		peer.state.Pitch = 0
		// 復活前後は別の生存期間とする。履歴補間で死亡地点から復活地点をつながないため。
		peer.spawnEpoch++
	}
	// 待機中には勝敗を決めない。復活期限の処理とは独立したガード。
	if !server.started {
		return
	}
	// 確定済みの結果を毎 Tick 再計算しない。
	if server.ended {
		return
	}
	// 残り 1 Tick の更新を終える時に終了する。次の Tick へ進めてから配信する順序と合わせる。
	if server.remainingTicks() > 1 {
		return
	}
	if server.admission.mode.teamSize() != 0 {
		scores := server.teamScores()
		for _, peer := range server.players {
			peer.state.Winner = scores[peer.team] >= scores[3-peer.team]
		}
		server.ended = true
		return
	}
	maximum := uint16(0)
	for _, peer := range server.players {
		if peer.state.Kills > maximum {
			maximum = peer.state.Kills
		}
	}
	for _, peer := range server.players {
		peer.state.Winner = peer.state.Kills == maximum
	}
	server.ended = true
}

// respawnPoint は前回の次から安全な候補を探す。全候補が塞がれても復活を永久に止めず順番の地点を返す。
func (server *Server) respawnPoint(id uint32) simulation.MapObject {
	if team := server.players[id].team; team != 0 {
		options := server.teamSpawnPoints(team)
		for _, spawn := range options {
			if server.spawnSafe(spawn, id) {
				return spawn
			}
		}
		return options[int(id)%len(options)]
	}
	first := server.nextRespawn
	for offset := 0; offset < len(server.spawns); offset++ {
		index := (first + offset) % len(server.spawns)
		if server.spawnSafe(server.spawns[index], id) {
			server.nextRespawn = (index + 1) % len(server.spawns)
			return server.spawns[index]
		}
	}
	server.nextRespawn = (first + 1) % len(server.spawns)
	return server.spawns[first]
}

// spawnsOverlap は初期配置と復活で同じキャラクターの占有範囲を検査する。
func (server *Server) spawnsOverlap(a, b simulation.Vec3) bool {
	body := server.field.Body
	return math.Abs(float64(a[0]-b[0])) < float64(body.Radius*2) &&
		math.Abs(float64(a[1]-b[1])) < float64(body.HalfHeight*2) &&
		math.Abs(float64(a[2]-b[2])) < float64(body.Radius*2)
}

// spawnSafe は生存者との重なりと静的衝突の横方向押出しを調べ、復活地点の候補を絞る。
func (server *Server) spawnSafe(spawn simulation.MapObject, id uint32) bool {
	for _, peer := range server.players {
		if peer.id == id {
			continue
		}
		if peer.state.LifeState != 0 {
			continue
		}
		if server.spawnsOverlap(spawn.Position, peer.motion.Position) {
			return false
		}
	}
	resolved := server.field.Move(spawn.Position, simulation.Vec3{})
	// 壁に埋まって横へ大きく押し出される地点は避ける。縦の接地補正はここでは拒否しない。
	if math.Abs(float64(resolved.Position[0]-spawn.Position[0])) > .05 {
		return false // 壁に埋まって横へ押し出される位置なので出現させない。
	}
	return math.Abs(float64(resolved.Position[2]-spawn.Position[2])) <= .05
}

// playerSnapshot は正式状態のコピーに配信用の位置・残り ms を詰める。正式状態そのものを書き換えない。
func (server *Server) playerSnapshot(peer *session) protocol.PlayerState {
	state := peer.state
	state.Position = peer.motion.Position
	state.VerticalVelocity = peer.motion.VerticalVelocity
	state.Grounded = peer.motion.Grounded
	state.RespawnRemainingMS = 0
	state.ReloadRemainingMS = 0
	// 既存 C++ と同じ float32 計算後の整数切り捨て。Snapshot Tick とは別に配信時の時計を使う。
	if peer.respawnAt > server.tick {
		state.RespawnRemainingMS = uint32(float32(peer.respawnAt-server.tick) * (float32(1) / 60) * 1000)
	}
	if peer.reloadAt > server.tick {
		state.ReloadRemainingMS = uint32(float32(peer.reloadAt-server.tick) * (float32(1) / 60) * 1000)
	}
	return state
}
