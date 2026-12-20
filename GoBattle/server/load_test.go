// 負荷試験向けのサーバー構成を検証するテスト。

package server

import (
	"testing"

	"hkframework/battle/simulation"
)

func TestLoadCapacityRequiresExplicitConstructor(t *testing.T) {
	world := simulation.MapData{Objects: []simulation.MapObject{{Type: simulation.PlayerSpawnObject}}}
	body := simulation.DefaultBody()
	if _, err := New(world, body, 101, 0, DefaultSettings()); err == nil {
		t.Fatal("normal capacity limit removed")
	}
	for _, capacity := range []int{20, 50, 100} {
		battle, err := NewLoadTest(world, body, capacity, capacity, DefaultSettings())
		if err != nil {
			t.Fatal(err)
		}
		if !battle.loadTestFirst20 || battle.maxPlayers != capacity {
			t.Fatal("load test did not preserve requested simulation capacity")
		}
	}
	if _, err := NewLoadTest(world, body, 101, 0, DefaultSettings()); err == nil {
		t.Fatal("test capacity exceeded fixed limit")
	}
}
