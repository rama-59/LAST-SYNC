// 戦闘イベントの符号化、復号と入力検証を検証するテスト。

package protocol

import (
	"bytes"
	"testing"
)

func TestCombatEventsPacketBoundaryAndValidation(t *testing.T) {
	trace, err := EncodeQuantizedTrace(Trace{ShotID: 1, ShooterID: 2, Tick: 7, Endpoint: [3]float32{1, 2, 3}}, 0, 1)
	if err != nil {
		t.Fatal(err)
	}
	events := make([]CombatEvent, 128)
	for i := range events {
		events[i] = CombatEvent{Type: QuantizedShotTrace, Payload: trace}
	}
	data, count, err := EncodeCombatEvents(10, events)
	if err != nil {
		t.Fatal(err)
	}
	if count != (MaxEventDatagram-HeaderSize-EventBatchHeaderSize)/(EventEntryHeaderSize+len(trace)) || len(data)+HeaderSize > MaxEventDatagram {
		t.Fatalf("unexpected packing: count=%d bytes=%d", count, len(data)+HeaderSize)
	}
	tick, decoded, err := DecodeCombatEvents(data)
	if err != nil || tick != 10 || len(decoded) != count || !bytes.Equal(decoded[0].Payload, trace) {
		t.Fatal("batch roundtrip mismatch", err)
	}
	for end := 0; end < len(data); end++ {
		if _, _, err := DecodeCombatEvents(data[:end]); err == nil {
			t.Fatalf("truncated batch accepted at%d", end)
		}
	}
	for _, invalid := range [][]byte{append(append([]byte(nil), data...), 0), append([]byte{99}, data[1:]...), {1, 0, 0, 0, 0, 0}} {
		if _, _, err := DecodeCombatEvents(invalid); err == nil {
			t.Fatal("invalid batch accepted")
		}
	}
	if _, _, err := EncodeCombatEvents(1, []CombatEvent{{Type: Reliable, Payload: trace}}); err == nil {
		t.Fatal("reliable nesting accepted")
	}
}
