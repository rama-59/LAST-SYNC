// 可視対象の定義と識別情報の通信を検証するテスト。

package protocol

import (
	"reflect"
	"testing"
)

func TestScopedDefinitionAndIdentifiedMetadata(t *testing.T) {
	definitions := []SlotDefinition{{Slot: 4, Generation: 7, Active: true, Scoped: true, EffectiveTick: 30, ClientID: 70000, ObjectID: 80000,
		Anchor: PublicState{Position: [3]int32{-10000, 200, 30000}}}, {Slot: 5, Generation: 9, Scoped: true, EffectiveTick: 31}}
	encoded, err := EncodeVisibilityDefinitions(definitions)
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := DecodeSlotDefinitions(encoded)
	if err != nil || !reflect.DeepEqual(decoded, definitions) {
		t.Fatal(decoded, err)
	}
	for size := 0; size < len(encoded); size++ {
		if _, err := DecodeSlotDefinitions(encoded[:size]); err == nil {
			t.Fatal("truncated definition accepted")
		}
	}
	metadata := []PlayerMeta{{Slot: 4, Generation: 7, ClientID: 70000, Kills: 3}}
	encoded, err = EncodeIdentifiedMetadata(30, metadata)
	if err != nil {
		t.Fatal(err)
	}
	tick, decodedMeta, err := DecodePlayerMetadata(encoded)
	if err != nil || tick != 30 || !reflect.DeepEqual(decodedMeta, metadata) {
		t.Fatal(decodedMeta, err)
	}
}
