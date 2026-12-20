// スナップショットに付随するイベントの符号化と復号を検証するテスト。

package protocol

import "testing"

func TestSnapshotEventsBudgetAndValidation(t *testing.T) {
	shot, err := EncodeQuantizedTrace(Trace{ShotID: 2, ShooterID: 2, Tick: 7}, 0, 1)
	if err != nil {
		t.Fatal(err)
	}
	events := make([]CombatEvent, 128)
	for i := range events {
		events[i] = CombatEvent{Type: QuantizedShotTrace, Payload: shot}
	}
	snapshot, _, err := EncodeDeltaSnapshot(7, 1000, 0, 0, 1, 0, OwnState{Generation: 1}, nil)
	if err != nil {
		t.Fatal(err)
	}
	combined, count, err := EncodeDeltaSnapshotEvents(snapshot, 7, events)
	if err != nil {
		t.Fatal(err)
	}
	if count < 1 {
		t.Fatal("no event fit")
	}
	if count >= len(events) {
		t.Fatal("unbounded bundle")
	}
	if len(combined)+HeaderSize > 1200 {
		t.Fatal("oversize datagram")
	}
	if _, _, err = DecodeSnapshotEvents(combined); err != nil {
		t.Fatal(err)
	}
	for size := 0; size < len(combined); size++ {
		if _, _, err = DecodeSnapshotEvents(combined[:size]); err == nil {
			t.Fatal("truncated packet accepted", size)
		}
	}
	if _, count, err = encodeSnapshotEvents(make([]byte, QuantizedPayloadBudget), 7, events); err != nil || count != 0 {
		t.Fatal("no-room fallback", err)
	}
	wrong, _, _ := EncodeDeltaSnapshotEvents(snapshot, 8, events)
	if _, _, err = DecodeSnapshotEvents(wrong); err == nil {
		t.Fatal("different snapshot and bundle ticks accepted")
	}
}
