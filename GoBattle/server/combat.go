// 射撃、リロード、ダメージと戦闘通知の処理を担当するファイル。

package server

import (
	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
	"math"
)

// magazineSize は満タン時の装弾数。
const magazineSize = protocol.MaxAmmo

// reloadTicks はリロードにかかるTick数。
const reloadTicks = protocol.ReloadTicks

// fireIntervalTicks は連射の最小間隔（Tick）。
const fireIntervalTicks = 7

// respawnTicks は死亡から復活までのTick数。
const respawnTicks = protocol.RespawnTicks

// shotDistance は射撃の最大射程（m）。
const shotDistance float32 = 300

// recordHistory は現在 Tick の位置と生存・復活世代を記録する。再入場用に保持中の人も対象。
func (server *Server) recordHistory(ids []uint32) {
	for _, id := range ids {
		peer := server.players[id]
		server.history.Record(id, simulation.Sample{Tick: server.tick, Position: peer.motion.Position,
			Yaw: peer.state.Yaw, CrouchStep: float32(peer.motion.CrouchStep), SpawnEpoch: peer.spawnEpoch, Alive: peer.state.LifeState == 0})
	}
}

// startReload は弾数を即時回復させず、60 Hz の Tick で完了予定を置く。
func (server *Server) startReload(peer *session) {
	// 死亡中に弾倉回復の予約を作らない。復活時の初期化が弾数を決める。
	if peer.state.LifeState != 0 {
		return
	}
	// 連打で完了予定を後ろへ延ばさない。開始済みの期限を維持する。
	if peer.state.Reloading {
		return
	}
	// 満タンなら待ち状態へ移る必要がない。射撃を不要に禁止しない。
	if peer.state.Ammo >= magazineSize {
		return
	}
	peer.state.Reloading = true
	peer.state.Aiming = false
	peer.reloadAt = server.tick + reloadTicks
}

// updateShooting はリロード完了→射撃の受理→命中処理の順に進める。ids は呼出元で ID 順に整列済み。
func (server *Server) updateShooting(ids []uint32, commands map[uint32]protocol.Command) error {
	for _, id := range ids {
		peer := server.players[id]
		if peer.state.Reloading {
			if server.tick >= peer.reloadAt {
				peer.state.Ammo = magazineSize
				peer.state.Reloading = false
				peer.reloadAt = 0
			}
		}
	}
	// 待機中は発射や弾の消費を確定しない。リロード期限の更新とは分けて扱う。
	if !server.started {
		return nil
	}
	// 確定した結果に追加のダメージ・戦績を加えない。
	if server.ended {
		return nil
	}
	var accepted []uint32
	for _, id := range ids {
		peer := server.players[id]
		command := commands[id]
		if peer.state.LifeState != 0 {
			continue
		}
		if command.Buttons&protocol.ButtonReload != 0 {
			server.startReload(peer)
		}
		if peer.state.Reloading {
			continue
		}
		if peer.motion.Sprinting || command.Buttons&protocol.ButtonFire == 0 {
			continue
		}
		if peer.state.Ammo == 0 {
			server.startReload(peer)
			continue
		}
		// 発射間隔は入力頻度でなくサーバー Tick で制限する。押下連打で連射速度を上げさせない。
		if server.tick < peer.nextFire {
			continue
		}
		peer.nextFire = server.tick + fireIntervalTicks
		peer.state.Ammo--
		accepted = append(accepted, id)
	}
	// 同じ Tick の全射撃を先に受理する。先行する命中で後の軌跡を消さない。
	for _, id := range accepted {
		if server.metrics != nil {
			if server.metrics.active(metricNow()) {
				server.metrics.shots++
				if _, exists := server.metrics.shotsByClient[id]; exists {
					server.metrics.shotsByClient[id]++
				} else if len(server.metrics.shotsByClient) < metricClientCapacity {
					server.metrics.shotsByClient[id] = 1
				}
			}
		}
		if err := server.fire(server.players[id], commands[id]); err != nil {
			return err
		}
	}
	return nil
}

// oldestShotTick は射撃の起点として受け付ける最も古い Tick を返す。
// 正規のクライアントの遅れは、巻き戻しの上限に警告許容を足した範囲に収まる。
func (server *Server) oldestShotTick() uint32 {
	allowedTicks := server.settings.maximumRewindTicks()
	toleranceTicks := protocol.MillisecondsToTicks(float32(server.settings.RewindWarningToleranceMS))
	allowedWholeTicks := uint32(math.Ceil(float64(allowedTicks + toleranceTicks)))

	// 試合開始直後は遡れる Tick がないので 0 を下限にする
	if server.tick < allowedWholeTicks {
		return 0
	}
	return server.tick - allowedWholeTicks
}

// fire は受理済み射撃の射線と命中を確定する。対象の過去参照は現在 Tick からの巻き戻し上限に収める。
func (server *Server) fire(shooter *session, command protocol.Command) error {
	const radians float32 = 3.14159265358979323846 / 180
	yaw, pitch := command.Yaw*radians, command.Pitch*radians
	sinYaw, cosYaw := float32(math.Sin(float64(yaw))), float32(math.Cos(float64(yaw)))
	horizontal := float32(math.Cos(float64(pitch)))
	direction := simulation.Vec3{sinYaw * horizontal, float32(math.Sin(float64(pitch))), cosYaw * horizontal}
	length := float32(math.Sqrt(float64(direction[0]*direction[0] + direction[1]*direction[1] + direction[2]*direction[2])))
	for axis := range direction {
		direction[axis] /= length
	}
	spawnTick := command.Tick
	// 未来の姿勢は存在しないので現在 Tick を上限にする。
	if spawnTick > server.tick {
		spawnTick = server.tick
	}
	// 古すぎる Tick を名乗って、射手が遠い過去の位置から撃つことを防ぐ。
	originTick := spawnTick
	oldestTick := server.oldestShotTick()
	if originTick < oldestTick {
		originTick = oldestTick
	}

	origin := shooter.motion.Position
	step := float32(shooter.motion.CrouchStep)
	// 射手の過去位置がなければ現在位置を使う。対象側の巻き戻しとは別の参照時刻。
	if sample, ok := server.history.At(shooter.id, float64(originTick)); ok {
		origin = sample.Position
		step = sample.CrouchStep
	}
	origin, shooterBody := server.field.Body.Posture(origin, step)
	origin[0] += sinYaw * .75
	origin[1] += shooterBody.HalfHeight * .5
	origin[2] += cosYaw * .75
	// 入力の到着遅延と表示遅延を合わせ、現在から許可された範囲の相手だけを判定する。
	// 小数 Tick を保ち、上限 0 では現在の位置を参照する。開始直後の下限は 0 とする。
	maximumRewindTicks := server.settings.maximumRewindTicks()
	oldestTargetTick := math.Max(0, float64(server.tick)-float64(maximumRewindTicks))
	referenceTick := math.Max(oldestTargetTick, float64(spawnTick)-float64(simulation.ClampRewind(command.ViewDelayTicks, maximumRewindTicks)))
	mapHit := server.field.Raycast(origin, direction, shotDistance)
	playerHit := simulation.RaycastPlayers(origin, direction, shotDistance, &server.history, referenceTick, shooter.id, server.field.Body)
	hitPlayer := playerHit.Found
	if mapHit.Found {
		if playerHit.Found {
			// 同距離も壁を優先する。壁面と重なる相手へ遮蔽越しのダメージを与えない。
			if mapHit.Distance <= playerHit.Distance {
				hitPlayer = false
			}
		}
	}
	trace := protocol.Trace{ShotID: server.nextShotID, ShooterID: shooter.id, Tick: spawnTick, Origin: origin}
	server.nextShotID++
	if server.nextShotID == 0 {
		server.nextShotID = 0x80000000
	}
	for axis := range direction {
		trace.Endpoint[axis] = origin[axis] + direction[axis]*shotDistance
	}
	// 種類 2 は相手への命中。種類 1 は壁、初期値 0 は最大射程まで届いたミス。
	if hitPlayer {
		trace.Endpoint = playerHit.Point
		trace.Kind = 2
	} else if mapHit.Found {
		trace.Endpoint = mapHit.Point
		trace.Kind = 1
	}
	server.recordReplayShot(trace)
	victimID := uint32(0)
	if hitPlayer {
		victimID = playerHit.ClientID
	}

	index := server.slotByClient[shooter.id]
	slot := &server.wireSlots[index]
	data, err := protocol.EncodeQuantizedTrace(trace, index, slot.definition.Generation)
	if err != nil {
		return err
	}
	if server.metrics != nil {
		if server.metrics.active(metricNow()) {
			server.metrics.quantShotBytes.observe(float64(len(data)))
		}
	}
	err = server.sendTraceEvent(shooter, victimID, protocol.QuantizedShotTrace, data)

	if err != nil {
		return err
	}
	if hitPlayer {
		target := server.players[playerHit.ClientID]
		if target != nil {
			return server.damage(shooter, target, playerHit.Point)
		}
	}
	return nil
}

// damage は現在の HP をサーバーだけで更新し、死亡時だけ戦績と復活期限を変更する。
func (server *Server) damage(attacker, target *session, point simulation.Vec3) error {
	// C++ と同じく、死亡済みの射手は受理済み軌跡を出すが追加ダメージは与えない。
	if attacker.state.LifeState != 0 {
		return nil
	}
	// 同じ Tick に別の弾で死亡済みなら、死亡回数やキルを重ねて加算しない。
	if target.state.LifeState != 0 {
		return nil
	}
	if attacker.id == target.id || (attacker.team != 0 && attacker.team == target.team) {
		return nil
	}
	damage := uint16(10)
	if target.state.HP < damage {
		damage = target.state.HP
	}
	target.state.HP -= damage
	attacker.damageDealt += uint32(damage)
	data, err := protocol.EncodeDamage(server.tick, attacker.id, target.id, point, damage)
	if err != nil {
		return err
	}
	if err = server.sendDamage(attacker, target, data); err != nil {
		return err
	}
	// 生存中はダメージ通知までで終える。死亡通知・復活予約は HP が尽きた時だけ。
	if target.state.HP != 0 {
		return nil
	}
	server.eliminate(target)
	target.killerID = attacker.id
	attacker.state.Kills++
	server.emitActivity("KILL", attacker.id, target.id, nil)
	data, err = protocol.EncodeKill(server.tick, attacker.id, target.id)
	if err != nil {
		return err
	}
	return server.broadcast(protocol.PlayerKilled, data, true)
}

// broadcast は通知の重要度に応じて即時送信か ACK 待ちキューを選ぶ。確実送信の実送信は flush が担当する。
func (server *Server) broadcast(kind protocol.PacketType, data []byte, reliable bool) error {
	for _, peer := range server.sessions {
		if reliable {
			if err := peer.reliable.Queue(kind, data); err != nil {
				// 追い付けない一接続を切り離す。試合全体は停止しない。
				peer.deliveryFailed = true
			}
			continue
		}
		if err := server.send(peer, kind, data); err != nil {
			return err
		}
	}
	return nil
}
