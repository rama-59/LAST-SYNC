package loadbot

import (
	"encoding/binary"
	"math"
	"sort"
	"time"

	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
)

const (
	battleRoyaleMode = 5
	brOpeningDelay   = 8 * time.Second
)

// matchView はこの接続に届いた試合情報だけを保持する。
type matchView struct {
	mode, team byte
	tick       uint32
	enemies    [4]uint32
	center     simulation.Vec3
	radius     float64
}

type matchBot struct {
	view                                                 matchView
	own                                                  protocol.OwnState
	started, finished                                    bool
	wrongMap, seekingRing                                bool
	route                                                PlayRoute
	patrol                                               simulation.Vec3
	target                                               uint32
	aimYaw, aimPitch                                     float64
	targetDistance, lateralAimOffset, highAimOffset      float64
	brFireAfter                                          time.Time
	nextThink, patrolUntil, reactAt, nextShot, lastInput time.Time
}

// readPlayStatus はスナップショットと同じストリームの正式な所属・リング・戦績を反映する。
func (client *bot) readPlayStatus(data []byte) {
	if len(data) < 26 || binary.BigEndian.Uint64(data) != client.deltaHistory.StreamID {
		return
	}
	view := matchView{mode: data[12], team: data[13], tick: binary.BigEndian.Uint32(data[8:12])}
	if client.play.view.mode != 0 && !protocol.TickAfter(view.tick, client.play.view.tick) {
		return
	}
	count := int(data[21])
	switch view.mode {
	case 5:
		if len(data) != 38 || count != 0 || view.team != 0 {
			return
		}
		view.radius = float64(binary.BigEndian.Uint16(data[19:21])) / 10
		for i := range view.center {
			view.center[i] = float32(int16(binary.BigEndian.Uint16(data[22+2*i:]))) / 10
		}
		client.result.DamageDealt = binary.BigEndian.Uint32(data[28:32])
		client.result.Kills = binary.BigEndian.Uint16(data[32:34])
	case 1, 2, 3, 4:
		if len(data) != 26+9*count || count > 2*int(view.mode) || view.team < 1 || view.team > 2 {
			return
		}
		enemies, friends := 0, 0
		var ownKills uint16
		for i := 0; i < count; i++ {
			row := data[22+9*i:]
			id := binary.BigEndian.Uint32(row)
			if row[4] == view.team {
				if friends >= int(view.mode) {
					return
				}
				friends++
				if id == client.result.ClientID {
					ownKills = binary.BigEndian.Uint16(row[5:7])
				}
			} else {
				if row[4] < 1 || row[4] > 2 || enemies >= int(view.mode) {
					return
				}
				view.enemies[enemies] = id
				enemies++
			}
		}
		client.result.Kills = ownKills
	default:
		return
	}
	client.play.view = view
}

func (view *matchView) opponent(id uint32) bool {
	if view.mode == 5 {
		return true
	}
	for _, enemy := range view.enemies {
		if id == enemy {
			return true
		}
	}
	return false
}

func positionMeters(q [3]int32, step float64) simulation.Vec3 {
	return simulation.Vec3{float32(float64(q[0]) * step), float32(float64(q[1]) * step), float32(float64(q[2]) * step)}
}

// updatePlayPosition は避難中の移動を本人の確定座標で測る。リング中心の移動は距離に算入しない。
func (client *bot) updatePlayPosition(snapshot protocol.DeltaSnapshotData) {
	p := &client.play
	if p.seekingRing && p.started && p.own.HP != 0 && snapshot.Own.HP != 0 {
		old := positionMeters(p.own.Position, protocol.PositionStepOwn)
		now := positionMeters(snapshot.Own.Position, protocol.PositionStepOwn)
		center := p.view.center
		client.result.RingProgressMeters += math.Hypot(float64(old[0]-center[0]), float64(old[2]-center[2])) -
			math.Hypot(float64(now[0]-center[0]), float64(now[2]-center[2]))
	}
	p.own = snapshot.Own
	p.started = snapshot.Flags&1 != 0
	p.finished = snapshot.Flags&2 != 0
}

type opponentPosition struct {
	id       uint32
	position simulation.Vec3
	distance float64
}

// chooseShotAim は一発分の狙いを決める。密集時は横に逸れた弾が隣の人に当たりやすいため、高さもずらす。
func (client *bot) chooseShotAim() {
	torsoAimChance := .20
	if client.play.view.mode == battleRoyaleMode {
		torsoAimChance = .05
	}
	body := client.config.Terrain.field.Body
	side := client.random.Float64()*2 - 1
	if client.random.Float64() < torsoAimChance {
		client.play.lateralAimOffset = side * .45 * float64(body.Radius)
		client.play.highAimOffset = 0
		return
	}
	client.play.lateralAimOffset = math.Copysign((2.1+math.Abs(side)*2)*float64(body.Radius), side)
	client.play.highAimOffset = (1.6 + math.Abs(side)*.6) * float64(body.HalfHeight)
}

// nearestOpponent は観測範囲内の生存中の敵だけから、遮蔽のない近い相手を選ぶ。
func (client *bot) nearestOpponent(own simulation.Vec3) (opponentPosition, bool) {
	var candidates [protocol.MaxWireSlots]opponentPosition
	count := 0
	rangeMeters := 75.0
	if client.play.view.mode == battleRoyaleMode {
		rangeMeters = 38
	}
	for slot, known := range client.publicKnown {
		def, state := client.definitions[slot], client.publicStates[slot]
		if !known || !def.Active || !state.Alive || def.ClientID == 0 || def.ClientID == client.result.ClientID ||
			client.tick-client.publicTicks[slot] > protocol.TicksPerSecond || (!client.config.FreeForAll && !client.play.view.opponent(def.ClientID)) {
			continue
		}
		pos := positionMeters(state.Position, protocol.PositionStepPublic)
		distance := math.Hypot(float64(pos[0]-own[0]), float64(pos[2]-own[2]))
		if distance > rangeMeters || distance < .05 {
			continue
		}
		candidates[count] = opponentPosition{def.ClientID, pos, distance}
		count++
	}
	near := candidates[:count]
	sort.Slice(near, func(i, j int) bool { return near[i].distance < near[j].distance })
	// 密集時にも1人の思考で行う射線判定を制限する。
	for _, enemy := range near[:min(6, count)] {
		if client.config.Terrain.CanSee(own, enemy.position) {
			return enemy, true
		}
	}
	return opponentPosition{}, false
}

// thinkMatch は射撃と移動を独立して決め、リング際では交戦中でも内側へ移動する。
func (client *bot) thinkMatch(now time.Time) {
	p := &client.play
	p.nextThink = now.Add(time.Duration(150+client.random.Intn(50)) * time.Millisecond)
	own := positionMeters(p.own.Position, protocol.PositionStepOwn)
	enemy, found := client.nearestOpponent(own)
	if enemy.id != p.target {
		p.target = enemy.id
		if found {
			baseMS, jitterMS := 220, 190
			if p.view.mode == battleRoyaleMode {
				baseMS, jitterMS = 1200, 801
			}
			p.reactAt = now.Add(time.Duration(baseMS+client.random.Intn(jitterMS)) * time.Millisecond)
			client.chooseShotAim()
		}
	}
	if found {
		p.targetDistance = enemy.distance
		p.aimYaw = math.Atan2(float64(enemy.position[0]-own[0]), float64(enemy.position[2]-own[2])) * 180 / math.Pi
		p.aimPitch = math.Atan2(float64(enemy.position[1]-own[1])-.3, enemy.distance) * 180 / math.Pi
	}
	if p.view.mode == 5 {
		distance := math.Hypot(float64(own[0]-p.view.center[0]), float64(own[2]-p.view.center[2]))
		margin := math.Min(25, p.view.radius*.28)
		if distance >= p.view.radius-margin {
			p.seekingRing = true
		}
		if distance <= math.Max(.3, p.view.radius-2*margin) {
			p.seekingRing = false
		}
	}
	var goal simulation.Vec3
	switch {
	case p.seekingRing:
		goal = p.view.center
		client.result.RingMoves++
	case found && enemy.distance > 21 && p.view.mode != battleRoyaleMode:
		goal = enemy.position
	case found:
		client.move = [3]float32{}
		return
	default:
		if !now.Before(p.patrolUntil) || math.Hypot(float64(p.patrol[0]-own[0]), float64(p.patrol[2]-own[2])) < 2 {
			radius := 12.0
			p.patrol = p.view.center
			if p.view.mode == battleRoyaleMode {
				// 全員が同じリング中心へ集まらないよう、安全圏内では現在地の周辺を巡回する。
				p.patrol = own
				radius = math.Min(24, p.view.radius*.25)
			}
			angle := client.random.Float64() * 2 * math.Pi
			p.patrol[0] += float32(radius * math.Sin(angle))
			p.patrol[2] += float32(radius * math.Cos(angle))
			p.patrolUntil = now.Add(8 * time.Second)
		}
		goal = p.patrol
	}
	client.move = client.config.Terrain.Direction(own, goal, &p.route)
	if !found && (client.move[0] != 0 || client.move[2] != 0) {
		p.aimYaw = math.Atan2(float64(client.move[0]), float64(client.move[2])) * 180 / math.Pi
		p.aimPitch = 0
	}
}

// playInput は通常クライアントと同じ移動・照準・射撃ボタンを1フレーム分生成する。
func (client *bot) playInput(now time.Time) byte {
	p := &client.play
	delta := min(.1, max(0.0, now.Sub(p.lastInput).Seconds()))
	p.lastInput = now
	if !p.started || p.finished || p.own.HP == 0 || (p.view.mode == 0 && !client.config.FreeForAll) || now.Sub(client.lastSnapshot) > time.Second {
		if !p.started || p.finished {
			p.brFireAfter = time.Time{}
		}
		client.move = [3]float32{}
		p.target = 0
		p.nextThink = time.Time{}
		return 0
	}
	if p.view.mode == battleRoyaleMode && p.brFireAfter.IsZero() {
		p.brFireAfter = now.Add(brOpeningDelay)
	}
	if !now.Before(p.nextThink) {
		client.thinkMatch(now)
	}
	desiredYaw := p.aimYaw
	desiredPitch := p.aimPitch
	if p.target != 0 {
		desiredYaw += math.Atan2(p.lateralAimOffset, p.targetDistance) * 180 / math.Pi
		desiredPitch = min(85.0, p.aimPitch+math.Atan2(p.highAimOffset, p.targetDistance)*180/math.Pi)
	}
	turn := math.Remainder(desiredYaw-float64(client.yaw), 360)
	client.yaw = float32(math.Remainder(float64(client.yaw)+min(145*delta, max(-145*delta, turn)), 360))
	rise := desiredPitch - float64(client.pitch)
	client.pitch = float32(min(85.0, max(-85.0, float64(client.pitch)+min(95*delta, max(-95*delta, rise)))))
	if p.own.Ammo == 0 || (p.target == 0 && p.own.Ammo < protocol.MaxAmmo/2) {
		return protocol.ButtonReload
	}
	if p.target == 0 {
		return 0
	}
	if now.Before(p.reactAt) || now.Before(p.nextShot) || now.Before(p.brFireAfter) ||
		math.Abs(math.Remainder(desiredYaw-float64(client.yaw), 360)) > .12 || math.Abs(desiredPitch-float64(client.pitch)) > .25 {
		return protocol.ButtonAim
	}
	baseMS, jitterMS := 160, 110
	if p.view.mode == battleRoyaleMode {
		baseMS, jitterMS = 750, 401
	}
	p.nextShot = now.Add(time.Duration(baseMS+client.random.Intn(jitterMS)) * time.Millisecond)
	client.chooseShotAim()
	return protocol.ButtonAim | protocol.ButtonFire
}
