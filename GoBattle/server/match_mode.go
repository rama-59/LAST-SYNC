// ロビーで予約された試合の編成、リングとルール表示を管理する。
package server

import (
	"encoding/binary"
	"math"

	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
)

type matchMode byte

const (
	battleRoyale      matchMode = 5
	ringInitialRadius           = 410
	ringWaitTicks               = 60 * protocol.TicksPerSecond
	ringShrinkTicks             = 8 * 60 * protocol.TicksPerSecond
	ringDamage                  = 10
)

// teamSize はチーム戦の片側の人数を返す。
func (mode matchMode) teamSize() int {
	if mode >= 1 && mode <= 4 {
		return int(mode)
	}
	return 0
}

// capacity は選択した対戦形式の必要人数を返す。
func (mode matchMode) capacity() int {
	if mode == battleRoyale {
		return 100
	}
	return 2 * mode.teamSize()
}

// durationTicks は試合時計の長さを返す。BR はリング閉鎖後の最後のダメージも含む。
func (mode matchMode) durationTicks() uint32 {
	switch {
	case mode == battleRoyale:
		return ringWaitTicks + ringShrinkTicks + (protocol.MaxHP/ringDamage)*protocol.TicksPerSecond
	case mode.teamSize() > 0:
		return 3 * 60 * protocol.TicksPerSecond
	default:
		return matchTicks
	}
}

// teamSpawnPoints はマップに明示された陣営別の出現地点だけを使う。
func (server *Server) teamSpawnPoints(team byte) []simulation.MapObject {
	points := make([]simulation.MapObject, 0, 4)
	for _, spawn := range server.spawns {
		if (spawn.Position[0] < 0) == (team == 1) {
			points = append(points, spawn)
		}
	}
	return points
}

// supportsMode はカタログの対応形式と実際の出現地点の両方を確認する。
func (server *Server) supportsMode(mode matchMode) bool {
	if server == nil || mode < 1 || mode > battleRoyale || !server.allowedModes[mode] {
		return false
	}
	var points []simulation.MapObject
	if mode == battleRoyale {
		if len(server.spawns) < mode.capacity() || len(server.ringCenters()) == 0 {
			return false
		}
		points = server.spawns[:mode.capacity()]
	} else {
		for team := byte(1); team <= 2; team++ {
			spawns := server.teamSpawnPoints(team)
			if len(spawns) < mode.teamSize() {
				return false
			}
			points = append(points, spawns[:mode.teamSize()]...)
		}
	}
	for i, p := range points {
		contact := server.field.Move(p.Position, simulation.Vec3{})
		if !contact.Grounded || contact.Ceiling || server.field.OverlapsBody(contact.Position) {
			return false
		}
		for axis, value := range p.Position {
			if math.Abs(float64(contact.Position[axis]-value)) > .05 {
				return false
			}
		}
		for _, other := range points[:i] {
			if server.spawnsOverlap(p.Position, other.Position) {
				return false
			}
		}
	}
	return true
}

// placeMatchPlayers は開戦時に全員を配置し直し、待機中の移動履歴を消去する。
func (server *Server) placeMatchPlayers() {
	server.history = simulation.History{}
	mode := server.admission.mode
	for i, id := range server.sortedPlayerIDs() {
		peer := server.players[id]
		var spawn simulation.MapObject
		if mode == battleRoyale {
			spawn = server.spawns[i]
		} else {
			peer.team = byte(1 + i%2)
			spawn = server.teamSpawnPoints(peer.team)[i/2]
		}
		peer.motion = simulation.Motion{Position: spawn.Position}
		peer.state.Position, peer.state.Yaw, peer.state.Pitch = spawn.Position, spawn.RotationDegrees[1], 0
		peer.state.HP, peer.state.LifeState = protocol.MaxHP, 0
		peer.respawnAt, peer.deathTick = 0, 0
		peer.spawnEpoch++
	}
}

// teamScores は再接続待ちの選手も含め、両チームのキル数を合計する。
func (server *Server) teamScores() [3]uint16 {
	var scores [3]uint16
	for _, p := range server.players {
		scores[p.team] += p.state.Kills
	}
	return scores
}

// eliminate は死亡を一度確定した呼出側から使う。BR では復活を予約しない。
func (server *Server) eliminate(target *session) {
	target.killerID, target.spectatorTargetID = 0, 0
	target.state.HP = 0
	target.state.LifeState = 1
	target.state.Deaths++
	server.metricEvent("killed", target.id)
	target.deathTick = server.tick
	if server.admission.mode != battleRoyale {
		target.respawnAt = server.tick + respawnTicks
	}
	target.nextFire, target.reloadAt = 0, 0
	target.state.Reloading, target.state.Aiming = false, false
	target.state.CrouchStep = 0
	target.state.Crouching, target.state.Sprinting = false, false
	target.motion = simulation.Motion{Position: target.motion.Position}
}

// ringCenters は実際の身体で安定して立てる既存スポーンの床面を列挙する。
// 生存者の位置を参照せず、重複を除くことで同じ地点への抽選の偏りを防ぐ。
func (server *Server) ringCenters() []simulation.Vec3 {
	var centers []simulation.Vec3
	seen := make(map[simulation.Vec3]bool)
	const tolerance = .001
	for _, spawn := range server.spawns {
		position := spawn.Position
		valid := true
		for _, value := range position {
			if math.IsNaN(float64(value)) || math.IsInf(float64(value), 0) || math.Abs(float64(value)) > 3276 {
				valid = false
			}
		}
		if !valid || position[0]*position[0]+position[2]*position[2] > ringInitialRadius*ringInitialRadius {
			continue
		}
		// 初回接地の微小誤差だけを許す。空中やめり込みからの大きな補正は不採用。
		contact := server.field.Move(position, simulation.Vec3{})
		if !contact.Grounded || contact.Ceiling || server.field.OverlapsBody(contact.Position) {
			continue
		}
		for axis := range position {
			if math.Abs(float64(contact.Position[axis]-position[axis])) > tolerance {
				valid = false
			}
		}
		position = contact.Position
		position[1] -= server.field.Body.HalfHeight
		if position[0]*position[0]+position[2]*position[2] > ringInitialRadius*ringInitialRadius || math.Abs(float64(position[1])) > 3276 || !valid || seen[position] {
			continue
		}
		seen[position] = true
		centers = append(centers, position)
	}
	return centers
}

// ringRadius は全プレイヤーに共通の水平半径を返す。
func ringRadius(elapsed uint32) float32 {
	if elapsed <= ringWaitTicks {
		return ringInitialRadius
	}
	if elapsed >= ringWaitTicks+ringShrinkTicks {
		return 0
	}
	return ringInitialRadius * float32(ringWaitTicks+ringShrinkTicks-elapsed) / ringShrinkTicks
}

// ringCenter は待機後の縮小率と同じ割合で、原点から確定済みの床面中心へ移動する。
// 最終中心は初期円内にあるため、次の円は必ず以前の円に包含される。
func (server *Server) ringCenter(elapsed uint32) simulation.Vec3 {
	progress := float32(min(max(elapsed, uint32(ringWaitTicks))-ringWaitTicks, uint32(ringShrinkTicks))) / ringShrinkTicks
	final := server.admission.ringFinal
	return simulation.Vec3{final[0] * progress, final[1] * progress, final[2] * progress}
}

// liveRoyaleBody は接続の有無によらず、開始済みのBRでフィールドに残す生存者を判定する。
func (server *Server) liveRoyaleBody(p *session) bool {
	return p != nil && server.admission.mode == battleRoyale && server.started && !server.admission.finished && p.state.LifeState == 0
}

// forfeitRoyale は明示退出または参加権の取り消しだけを脱落として記録する。
func (server *Server) forfeitRoyale(p *session) {
	if !server.ended && server.liveRoyaleBody(p) {
		server.eliminate(p)
		server.emitActivity("FORFEIT", p.id, 0, nil)
	}
}

// updateBattleRoyale は全員のダメージを同じ tick で解決してから最後の生存者を決定する。
func (server *Server) updateBattleRoyale(ids []uint32) {
	elapsed := server.tick - server.startTick
	radius := ringRadius(elapsed)
	center := server.ringCenter(elapsed)
	damageDue := elapsed >= ringWaitTicks && elapsed%protocol.TicksPerSecond == 0
	var last *session
	alive := 0
	for _, id := range ids {
		p := server.players[id]
		if p.state.LifeState != 0 {
			continue
		}
		pos := p.motion.Position
		dx, dz := pos[0]-center[0], pos[2]-center[2]
		if damageDue && (radius == 0 || dx*dx+dz*dz > radius*radius) {
			if p.state.HP <= ringDamage {
				server.eliminate(p)
				server.emitActivity("RING", p.id, 0, nil)
				continue
			}
			p.state.HP -= ringDamage
		}
		last = p
		alive++
	}
	if alive <= 1 {
		server.ended = true
		if last != nil {
			last.state.Winner = true
		}
	}
}

// sendModeStatus は HUD 用のルール・得点・リングを送る。次回の全量再送で欠落を回復する。
func (server *Server) sendModeStatus(recipients, roster []uint32) error {
	mode := server.admission.mode
	scores := server.teamScores()
	data := make([]byte, 22, 98)
	// fixedUpdate は判定の直後に tick を進める。snapshot と同じ確定済み tick を通知する。
	stateTick := server.tick - 1
	binary.BigEndian.PutUint32(data[8:12], stateTick)
	data[12] = byte(mode)
	binary.BigEndian.PutUint16(data[14:16], scores[1])
	binary.BigEndian.PutUint16(data[16:18], scores[2])
	for _, id := range roster {
		if server.players[id].state.LifeState == 0 {
			data[18]++
		}
	}
	radiusDM := uint16(0)
	if mode == battleRoyale {
		elapsed := uint32(0)
		if server.started {
			elapsed = stateTick - server.startTick
		}
		radiusDM = uint16(math.Round(float64(ringRadius(elapsed) * 10)))
		for _, coordinate := range server.ringCenter(elapsed) {
			data = binary.BigEndian.AppendUint16(data, uint16(int16(math.Round(float64(coordinate*10)))))
		}
	}
	binary.BigEndian.PutUint16(data[19:21], radiusDM)
	if mode.teamSize() > 0 {
		data[21] = byte(len(roster))
		for _, id := range roster {
			data = binary.BigEndian.AppendUint32(data, id)
			data = append(data, server.players[id].team)
			data = binary.BigEndian.AppendUint16(data, server.players[id].state.Kills)
			data = binary.BigEndian.AppendUint16(data, server.players[id].state.Deaths)
		}
	}
	baseLength := len(data)
	for _, id := range recipients {
		p := server.sessions[id]
		if p.quantized == nil || p.quantized.delta == nil {
			continue
		}
		data = data[:baseLength]
		if mode == battleRoyale {
			data = binary.BigEndian.AppendUint32(data, p.damageDealt)
			data = binary.BigEndian.AppendUint16(data, p.state.Kills)
		}
		if mode != 0 {
			server.spectatorTarget(p)
			data = binary.BigEndian.AppendUint32(data, p.spectatorTargetID)
		}
		binary.BigEndian.PutUint64(data[:8], p.quantized.delta.StreamID)
		data[13] = p.team
		if server.ended {
			// 最終得点は結果スナップショットより先に同じ順序保証で渡す。
			p.quantized.finalModeStatus = append([]byte(nil), data...)
			continue
		}
		if err := server.send(p, protocol.MatchModeStatus, data); err != nil {
			return err
		}
	}
	return nil
}
