// 可視範囲の変化とイベント受信を検証するテスト。

package loadbot

import (
	"testing"
	"time"

	"hkframework/battle/internal/snapshots"
	"hkframework/battle/protocol"
)

func TestVisibilityReentryAndSplitReorder(t *testing.T) {
	now := time.Now()
	client := bot{started: now, deltaHistory: &snapshots.History{StreamID: 1}}
	anchor := protocol.PublicState{Alive: true}
	applyDefinition := func(slot byte, active bool, tick uint32) {
		t.Helper()
		data, err := protocol.EncodeVisibilityDefinitions([]protocol.SlotDefinition{{Slot: slot, Generation: 1, Active: active,
			Scoped: true, EffectiveTick: tick, ClientID: uint32(slot) + 2, ObjectID: uint32(slot) + 100, Anchor: anchor}})
		if err != nil {
			t.Fatal(err)
		}
		client.message(protocol.EntityDefinitions, data, now)
	}
	packet := func(slot byte, tick uint32, x int32) []byte {
		t.Helper()
		state := anchor
		state.Position[0] = x
		record, err := protocol.EncodeDeltaPublicRecord(slot, 1, state, anchor, 0, true, false)
		if err != nil {
			t.Fatal(err)
		}
		data, _, err := protocol.EncodeDeltaSnapshot(tick, 1000, 1, 0, 1, slot-1, protocol.OwnState{Generation: 1}, [][]byte{record})
		if err != nil {
			t.Fatal(err)
		}
		return data
	}
	applyDefinition(1, true, 10)
	applyDefinition(2, true, 10)
	client.message(protocol.QuantizedSnapshot, packet(2, 12, 22), now)
	client.message(protocol.QuantizedSnapshot, packet(1, 12, 11), now)
	if !client.publicKnown[1] || !client.publicKnown[2] {
		t.Fatal("second packet with same tick lost")
	}
	client.message(protocol.QuantizedSnapshot, packet(1, 11, 99), now)
	if client.publicStates[1].Position[0] != 11 {
		t.Fatal("old entity packet applied")
	}
	applyDefinition(1, false, 20)
	client.message(protocol.QuantizedSnapshot, packet(1, 19, 99), now)
	if client.publicKnown[1] {
		t.Fatal("exit undone by stale UDP")
	}
	applyDefinition(1, true, 30)
	client.message(protocol.QuantizedSnapshot, packet(1, 29, 99), now)
	if client.publicKnown[1] {
		t.Fatal("previous visibility interval applied")
	}
	client.message(protocol.QuantizedSnapshot, packet(1, 31, 33), now)
	client.message(protocol.QuantizedSnapshot, packet(1, 31, 33), now)
	if client.publicStates[1].Position[0] != 33 {
		t.Fatal("fixed anchor did not reconstruct")
	}
	applyDefinition(1, false, 20)
	if !client.publicKnown[1] {
		t.Fatal("old exit applied after reentry")
	}
	if client.result.InvalidPackets != 0 || client.result.MissingBaselines != 0 {
		t.Fatal(client.result)
	}
}

func TestTraceUsesDeliveryTickNotRewoundFireTick(t *testing.T) {
	now := time.Now()
	client := bot{started: now, deltaHistory: &snapshots.History{StreamID: 1}}
	client.definitions[1] = protocol.SlotDefinition{Slot: 1, Generation: 1, Active: true, Scoped: true, EffectiveTick: 30}
	trace, err := protocol.EncodeQuantizedTrace(protocol.Trace{ShooterID: 3, ShotID: 2, Tick: 15}, 1, 1)
	if err != nil {
		t.Fatal(err)
	}
	events := []protocol.CombatEvent{{Type: protocol.QuantizedShotTrace, Payload: trace}}
	old, _, err := protocol.EncodeCombatEvents(29, events)
	if err != nil {
		t.Fatal(err)
	}
	client.message(protocol.CombatEvents, old, now)
	if client.result.ShotTraces != 0 {
		t.Fatal("old visibility trace accepted")
	}
	current, _, err := protocol.EncodeCombatEvents(31, events)
	if err != nil {
		t.Fatal(err)
	}
	client.message(protocol.CombatEvents, current, now)
	if client.result.ShotTraces != 1 {
		t.Fatal("valid rewound trace dropped")
	}
}
