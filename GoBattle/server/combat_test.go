// 射撃、リロード、ダメージと戦闘通知の処理を検証するテスト。

package server

import (
	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
	"testing"
	"time"
)

func combatWorld(t *testing.T) *Server {
	t.Helper()
	world := simulation.MapData{Name: "combat", Objects: []simulation.MapObject{
		{Type: simulation.PlayerSpawnObject, Position: simulation.Vec3{0, 0, 0}},
		{Type: simulation.PlayerSpawnObject, Position: simulation.Vec3{0, 0, 100}},
	}}
	battle, err := New(world, simulation.DefaultBody(), 20, 0, DefaultSettings())
	if err != nil {
		t.Fatal(err)
	}
	for id := uint32(2); id <= 3; id++ {
		peer := &session{id: id, name: "Player", spawnEpoch: 1, state: protocol.PlayerState{ClientID: id, ObjectID: id + 10, HP: 100, Ammo: 30}, created: time.Now(), lastReceive: time.Now()}
		peer.motion.Position = world.Objects[id-2].Position
		battle.sessions[id] = peer
		battle.players[id] = peer
	}
	battle.startMatch()
	battle.recordHistory([]uint32{2, 3})
	if err := battle.ensureWireSlots(); err != nil {
		t.Fatal(err)
	}
	return battle
}

func TestShotDamageCooldownDeathRespawn(t *testing.T) {
	battle := combatWorld(t)
	ids := []uint32{2, 3}
	shot := protocol.Command{ClientID: 2, Buttons: 2}
	commands := map[uint32]protocol.Command{2: shot}
	for tick := uint32(0); tick <= 63; tick++ {
		battle.tick = tick
		shot.Tick = tick
		commands[2] = shot
		battle.recordHistory(ids)
		if err := battle.updateShooting(ids, commands); err != nil {
			t.Fatal(err)
		}
		battle.updateRules(ids)
	}
	shooter, target := battle.sessions[2], battle.sessions[3]
	if shooter.state.Ammo != 20 {
		t.Fatal("seven tick cooldown changed", shooter.state.Ammo)
	}
	if target.state.HP != 0 {
		t.Fatal("ten hits must kill", target.state.HP)
	}
	if target.state.LifeState != 1 {
		t.Fatal("death missing")
	}
	if target.respawnAt != 363 {
		t.Fatal("five second respawn deadline", target.respawnAt)
	}
	if shooter.state.Kills != 1 {
		t.Fatal("kill count")
	}
	if target.state.Deaths != 1 {
		t.Fatal("death count")
	}
	battle.tick = 362
	battle.updateRules(ids)
	if target.state.LifeState != 1 {
		t.Fatal("early respawn")
	}
	battle.tick = 363
	battle.updateRules(ids)
	if target.state.LifeState != 0 {
		t.Fatal("respawn missing")
	}
	if target.state.HP != 100 {
		t.Fatal("respawn HP")
	}
	if target.spawnEpoch != 2 {
		t.Fatal("history epoch not advanced")
	}
	if target.motion.Position != battle.spawns[1].Position {
		t.Fatal("respawn overlapped living shooter")
	}
}

func TestReloadAndMatchBoundary(t *testing.T) {
	battle := combatWorld(t)
	peer := battle.sessions[2]
	peer.state.Ammo = 1
	commands := map[uint32]protocol.Command{2: {ClientID: 2, Buttons: 6}}
	if err := battle.updateShooting([]uint32{2, 3}, commands); err != nil {
		t.Fatal(err)
	}
	if !peer.state.Reloading {
		t.Fatal("manual reload lost to attack")
	}
	if peer.state.Ammo != 1 {
		t.Fatal("shot accepted during reload")
	}
	battle.tick = 119
	battle.updateShooting([]uint32{2, 3}, nil)
	if !peer.state.Reloading {
		t.Fatal("reload finished early")
	}
	battle.tick = 120
	battle.updateShooting([]uint32{2, 3}, nil)
	if peer.state.Ammo != 30 {
		t.Fatal("reload did not fill")
	}
	if peer.state.Reloading {
		t.Fatal("reload not complete")
	}
	battle.tick = matchTicks - 2
	battle.updateRules([]uint32{2, 3})
	if battle.ended {
		t.Fatal("match ended early")
	}
	battle.tick++
	battle.updateRules([]uint32{2, 3})
	if !battle.ended {
		t.Fatal("match not ended on final simulated tick")
	}
	if !peer.state.Winner {
		t.Fatal("tied winner missing")
	}
	if !battle.sessions[3].state.Winner {
		t.Fatal("second tied winner missing")
	}
}

func TestSameTickAcceptanceAndWallOcclusion(t *testing.T) {
	battle := combatWorld(t)
	battle.sessions[3].state.HP = 10
	commands := map[uint32]protocol.Command{2: {ClientID: 2, Buttons: 2}, 3: {ClientID: 3, Buttons: 2, Yaw: 180}}
	if err := battle.updateShooting([]uint32{2, 3}, commands); err != nil {
		t.Fatal(err)
	}
	if battle.nextShotID != 0x80000002 {
		t.Fatal("same tick shot erased")
	}
	if battle.sessions[3].state.Ammo != 29 {
		t.Fatal("second shot not accepted")
	}
	if battle.sessions[2].state.HP != 100 {
		t.Fatal("dead attacker applied damage unlike C++")
	}
	wall := simulation.MapData{Objects: []simulation.MapObject{{Collision: true, Position: simulation.Vec3{0, 0, 50}, Scale: simulation.Vec3{1, 1, 1}, CollisionHalf: simulation.Vec3{5, 5, .5}}}}
	battle = combatWorld(t)
	battle.field = simulation.BuildField(wall, simulation.DefaultBody())
	if err := battle.updateShooting([]uint32{2, 3}, commands); err != nil {
		t.Fatal(err)
	}
	if battle.sessions[3].state.HP != 100 {
		t.Fatal("shot passed through map")
	}
}

// 実際の射撃経路を通し、上限より古い射線上の位置で現在の相手へダメージが入らないことを確認する。
func TestShotRewindFromCurrentServerTick(t *testing.T) {
	tests := []struct {
		name              string
		serverTick        uint32
		shotTick          uint32
		viewDelayTicks    float32
		maxRewindMS       uint32
		lastTickOnShotRay uint32
		wantHP            uint16
	}{
		{"old shot without display delay", 100, 60, 0, 250, 84, 100},
		{"arrival and display delay exceed limit", 100, 90, 15, 250, 84, 100},
		{"exact oldest allowed position", 100, 90, 15, 250, 85, 90},
		{"normal shot within limit", 100, 97, 6, 250, 91, 90},
		{"zero limit uses current position", 100, 60, 15, 0, 99, 100},
		{"zero limit permits current hit", 100, 60, 15, 0, 100, 90},
		{"early match clamps to zero", 5, 0, 15, 250, 0, 90},
		{"future shot uses current position", 100, 110, 0, 250, 99, 100},
		{"fractional oldest position is preserved", 100, 60, 15, 175, 89, 100},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			battle := combatWorld(t)
			battle.settings.MaxRewindMS = test.maxRewindMS
			target := battle.sessions[3]
			ids := []uint32{2, 3}
			// 最後に射線上にいた時刻の後で横へ移動する。毎 Tick の履歴を製品と同じ経路で記録する。
			for tick := uint32(0); tick <= test.serverTick; tick++ {
				battle.tick = tick
				target.motion.Position = simulation.Vec3{0, 0, 100}
				if tick > test.lastTickOnShotRay {
					target.motion.Position[0] = 10
				}
				battle.recordHistory(ids)
			}
			command := protocol.Command{
				ClientID:       2,
				Tick:           test.shotTick,
				Buttons:        protocol.ButtonFire,
				ViewDelayTicks: test.viewDelayTicks,
			}
			if err := battle.updateShooting(ids, map[uint32]protocol.Command{2: command}); err != nil {
				t.Fatal(err)
			}
			if target.state.HP != test.wantHP {
				t.Fatalf("target HP = %d, want %d", target.state.HP, test.wantHP)
			}
			if battle.sessions[2].state.Ammo != magazineSize-1 {
				t.Fatal("shot was not processed")
			}
		})
	}
}
