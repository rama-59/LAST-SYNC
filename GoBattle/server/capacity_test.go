package server

import (
	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
	"testing"
)

// Allocates state only, not a 100-client network or performance load test.
func TestNormalHundredPlayerCapacityAndWireSlots(t *testing.T) {
	world := simulation.MapData{Objects: []simulation.MapObject{{Type: simulation.PlayerSpawnObject}}}
	for _, capacity := range []int{1, 20, 21, 100} {
		s, err := New(world, simulation.DefaultBody(), capacity, 0, DefaultSettings())
		if err != nil {
			t.Fatal(capacity, err)
		}
		if s.loadTestFirst20 {
			t.Fatal("load-test mode enabled")
		}
		for id := uint32(2); id < uint32(capacity+2); id++ {
			p := &session{id: id, spawnEpoch: 1, confirmed: true, state: protocol.PlayerState{ClientID: id, ObjectID: id + 100, HP: 100, Ammo: 30}}
			s.players[id] = p
			s.sessions[id] = p
		}
		if err = s.ensureWireSlots(); err != nil || len(s.slotByClient) != capacity {
			t.Fatal("slot allocation", capacity, err)
		}
	}
	for _, capacity := range []int{0, 101} {
		if _, err := New(world, simulation.DefaultBody(), capacity, 0, DefaultSettings()); err == nil {
			t.Fatal("invalid accepted", capacity)
		}
	}
	if protocol.MaxPlayers != 20 {
		t.Fatal("per-packet legacy budget changed")
	}
}
