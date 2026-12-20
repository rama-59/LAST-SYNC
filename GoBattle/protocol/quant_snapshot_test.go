// 量子化された可視定義とスナップショットの通信形式を検証するテスト。

package protocol

import (
	"reflect"
	"testing"
)

func TestDefinitionAndMetadataMalformed(t *testing.T) {
	definitions := []SlotDefinition{{Slot: 1, Generation: 7, Active: true, Scoped: true, EffectiveTick: 30, ClientID: 2, ObjectID: 5, Anchor: PublicState{Position: [3]int32{-123, 456, 789}, Alive: true}}, {Slot: 2, Generation: 4, Scoped: true, EffectiveTick: 31}}
	data, err := EncodeVisibilityDefinitions(definitions)
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := DecodeSlotDefinitions(data)
	if err != nil || !reflect.DeepEqual(definitions, decoded) {
		t.Fatal("definition roundtrip", err)
	}
	for i := 0; i < len(data); i++ {
		if _, err := DecodeSlotDefinitions(data[:i]); err == nil {
			t.Fatal("truncated definition", i)
		}
	}
	if _, err := DecodeSlotDefinitions(append(append([]byte(nil), data...), 0)); err == nil {
		t.Fatal("trailing definition")
	}
	duplicate := append(definitions, definitions[0])
	if _, err := EncodeVisibilityDefinitions(duplicate); err == nil {
		t.Fatal("duplicate slot")
	}
	metadata := []PlayerMeta{{Slot: 1, Generation: 7, ClientID: 2, Kills: 4, Deaths: 2, Winner: true, Reloading: true, ReloadStartTick: 100}, {Slot: 2, Generation: 4, ClientID: 3, Dead: true, DeathTick: 90}}
	data, err = EncodeIdentifiedMetadata(130, metadata)
	if err != nil {
		t.Fatal(err)
	}
	tick, states, err := DecodePlayerMetadata(data)
	if err != nil || tick != 130 || !reflect.DeepEqual(metadata, states) {
		t.Fatal("metadata roundtrip", err)
	}
	for i := 0; i < len(data); i++ {
		if _, _, err := DecodePlayerMetadata(data[:i]); err == nil {
			t.Fatal("truncated metadata", i)
		}
	}
	if _, _, err := DecodePlayerMetadata(append(append([]byte(nil), data...), 0)); err == nil {
		t.Fatal("trailing metadata")
	}
	metadata[0].ClientID = 1
	if _, err := EncodeIdentifiedMetadata(0, metadata); err == nil {
		t.Fatal("invalid identity")
	}
}
