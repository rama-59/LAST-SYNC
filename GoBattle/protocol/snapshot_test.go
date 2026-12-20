// プレイヤー状態のスナップショットと妥当性検証を検証するテスト。

package protocol

import (
	"math"
	"testing"
)

func TestAuthoritativePlayerStateValidation(t *testing.T) {
	good := PlayerState{ClientID: 2, ObjectID: 4, HP: 100, Ammo: 30}
	if !good.valid() {
		t.Fatal("valid player rejected")
	}
	for _, change := range []func(*PlayerState){func(p *PlayerState) { p.HP = 0 }, func(p *PlayerState) { p.HP = 101 }, func(p *PlayerState) { p.Ammo = 31 }, func(p *PlayerState) { p.LifeState = 2 }, func(p *PlayerState) { p.ClientID = 0 }, func(p *PlayerState) { p.ObjectID = 0 }, func(p *PlayerState) { p.ReloadRemainingMS = 1 }, func(p *PlayerState) { p.RespawnRemainingMS = 1 }, func(p *PlayerState) { p.VerticalVelocity = float32(math.NaN()) }} {
		p := good
		change(&p)
		if p.valid() {
			t.Fatal("invalid player accepted", p)
		}
	}
	dead := good
	dead.HP = 0
	dead.LifeState = 1
	dead.RespawnRemainingMS = 5000
	if !dead.valid() {
		t.Fatal("dead player rejected")
	}
}
