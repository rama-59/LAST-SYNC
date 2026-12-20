// 受信した入力の蓄積とシミュレーションへの適用を検証するテスト。

package server

import (
	"hkframework/battle/protocol"
	"testing"
)

func TestInputActionsAndHoldBoundary(t *testing.T) {
	peer := session{id: 2}
	peer.pending.accumulate(protocol.Command{Sequence: 1, Buttons: 7, Move: [3]float32{1, 0, 0}})
	peer.pending.accumulate(protocol.Command{Sequence: 2, Buttons: 8, Move: [3]float32{0, 0, 1}, Yaw: 42})
	first := peer.command(100)
	if first.Buttons != 15 {
		t.Fatal("short actions lost")
	}
	if first.Sequence != 2 {
		t.Fatal("latest command not selected")
	}
	if first.Move[2] != 1 {
		t.Fatal("latest movement not selected")
	}
	for tick := uint32(101); tick <= 106; tick++ {
		command := peer.command(tick)
		if command.Buttons != protocol.ButtonAim {
			t.Fatal("held input lost or short action repeated")
		}
		if command.Sequence != 0 {
			t.Fatal("held command marked newly processed")
		}
		if command.Move[2] != 1 {
			t.Fatal("movement dropped before six ticks")
		}
		if command.Yaw != 42 {
			t.Fatal("aim lost")
		}
	}
	if peer.command(107).Move != [3]float32{} {
		t.Fatal("movement held too long")
	}
	if peer.state.LastProcessedSequence != 2 {
		t.Fatal("acknowledgement changed without input")
	}
}

func TestInputHoldAcrossTickWrap(t *testing.T) {
	peer := session{id: 2}
	peer.pending.accumulate(protocol.Command{Sequence: 9, Move: [3]float32{1, 0, 0}})
	peer.command(^uint32(0) - 2)
	if peer.command(3).Move[0] != 1 {
		t.Fatal("six tick hold at wrap")
	}
	if peer.command(4).Move[0] != 0 {
		t.Fatal("expired hold at wrap")
	}
}

// TestSprintInput は最新の保持状態と、ダッシュ中のADS・発砲禁止を確認する。
func TestSprintInput(t *testing.T) {
	battle := combatWorld(t)
	peer := battle.sessions[2]
	peer.pending.accumulate(protocol.Command{Sequence: 1, Buttons: protocol.ButtonCrouch})
	peer.pending.accumulate(protocol.Command{Sequence: 2, Buttons: protocol.ButtonSprint | protocol.ButtonAim | protocol.ButtonFire, Move: [3]float32{1, 0, 0}})
	ids := []uint32{2, 3}
	commands := battle.applyInputs(ids)
	if err := battle.updateShooting(ids, commands); err != nil {
		t.Fatal(err)
	}
	if !peer.state.Sprinting || peer.state.Crouching || peer.state.Aiming || peer.state.Ammo != 30 {
		t.Fatal(peer.state)
	}
	if peer.command(battle.tick+6).Buttons != protocol.ButtonSprint|protocol.ButtonAim || peer.command(battle.tick+7).Buttons != 0 {
		t.Fatal("movement hold boundary")
	}
}

// TestReloadCancelsAimSpeed はADS表示と移動速度が同じTickで切り替わることを確認する。
func TestReloadCancelsAimSpeed(t *testing.T) {
	battle := combatWorld(t)
	peer := battle.sessions[2]
	ids := []uint32{2, 3}
	peer.state.Ammo = 10
	for i := uint32(0); i <= reloadTicks+1; i++ {
		buttons := protocol.ButtonAim
		if i == 0 {
			buttons |= protocol.ButtonReload
		}
		peer.pending.accumulate(protocol.Command{Sequence: i + 1, Buttons: buttons, Move: [3]float32{1, 0, 0}})
		x := peer.motion.Position[0]
		commands := battle.applyInputs(ids)
		if err := battle.updateShooting(ids, commands); err != nil {
			t.Fatal(err)
		}
		speed := (peer.motion.Position[0] - x) * 60
		if peer.state.Aiming && (speed < 2.999 || speed > 3.001) || !peer.state.Aiming && (speed < 4.999 || speed > 5.001) {
			t.Fatalf("tick %d aim=%t speed=%.3f", i, peer.state.Aiming, speed)
		}
		battle.tick++
	}
	if !peer.state.Aiming {
		t.Fatal("aim not restored")
	}
}
