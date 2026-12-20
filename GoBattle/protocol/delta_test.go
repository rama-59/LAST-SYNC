// 差分スナップショットと受信確認の通信形式を検証するテスト。

package protocol

import (
	"bytes"
	"encoding/binary"
	"math"
	"reflect"
	"testing"
)

func deltaRecordForTest(t *testing.T, encoded []byte) DeltaPublicRecord {
	t.Helper()
	reader := quantReader{data: encoded}
	record := readDeltaPublic(&reader, YawBits, PitchBits)
	if !reader.done() {
		t.Fatal("record did not decode", reader.err)
	}
	return record
}

func TestDeltaPublicRoundTrip(t *testing.T) {
	base := PublicState{Position: [3]int32{-20000, 30000, -40000}, Yaw: 255, Pitch: 127, Alive: true}
	position := base
	position.Position = [3]int32{-20001, 30002, -39997}
	pose := base
	pose.Yaw, pose.Pitch, pose.ADS, pose.Reloading = 0, 0, true, true
	both := pose
	both.Position = position.Position
	cases := []struct {
		name     string
		current  PublicState
		full     bool
		teleport bool
		mask     byte
	}{
		{"full", base, true, false, 3},
		{"copy", base, false, false, 0},
		{"position", position, false, false, 1},
		{"pose", pose, false, false, 2},
		{"both", both, false, false, 3},
		{"teleport forces full", position, false, true, 3},
	}
	for _, test := range cases {
		t.Run(test.name, func(t *testing.T) {
			encoded, err := EncodeDeltaPublicRecord(127, math.MaxUint32, test.current, base, 3, test.full, test.teleport)
			if err != nil {
				t.Fatal(err)
			}
			record := deltaRecordForTest(t, encoded)
			if record.Mask != test.mask {
				t.Fatalf("mask %d, want %d", record.Mask, test.mask)
			}
			wantFull := test.full
			if test.teleport {
				wantFull = true
			}
			if record.Absolute != wantFull {
				t.Fatal("unexpected full fallback")
			}
			if record.Teleport != test.teleport {
				t.Fatal("teleport lost")
			}
			decoded, err := ResolveDeltaPublic(record, base)
			if err != nil {
				t.Fatal(err)
			}
			if decoded != test.current {
				t.Fatalf("got %+v, want %+v", decoded, test.current)
			}
			full, err := EncodeDeltaPublicRecord(127, math.MaxUint32, test.current, base, 0, true, test.teleport)
			if err != nil {
				t.Fatal(err)
			}
			fullState, err := ResolveDeltaPublic(deltaRecordForTest(t, full), PublicState{})
			if err != nil {
				t.Fatal(err)
			}
			if fullState != decoded {
				t.Fatal("full/delta mismatch")
			}
		})
	}
}

func TestDeltaIntegerBoundariesAndFallback(t *testing.T) {
	minimum := PublicState{Position: [3]int32{math.MinInt32, math.MinInt32, math.MinInt32}}
	maximum := PublicState{Position: [3]int32{math.MaxInt32, math.MaxInt32, math.MaxInt32}}
	for _, pair := range [][2]PublicState{{minimum, maximum}, {maximum, minimum}} {
		encoded, err := EncodeDeltaPublicRecord(0, math.MaxUint32, pair[0], pair[1], 60, false, false)
		if err != nil {
			t.Fatal(err)
		}
		record := deltaRecordForTest(t, encoded)
		if !record.Absolute {
			t.Fatal("overflow must use full state")
		}
		if len(encoded) != 25 {
			t.Fatalf("maximum full record is %d bytes", len(encoded))
		}
		state, err := ResolveDeltaPublic(record, pair[1])
		if err != nil {
			t.Fatal(err)
		}
		if state != pair[0] {
			t.Fatal("int32 boundary changed")
		}
	}
	// 原点付近では差分の基準年齢が増えるだけなので、短い絶対値へ戻す。
	encoded, err := EncodeDeltaPublicRecord(0, 1, PublicState{Yaw: 1, Position: [3]int32{1}}, PublicState{}, 3, false, false)
	if err != nil {
		t.Fatal(err)
	}
	if !deltaRecordForTest(t, encoded).Absolute {
		t.Fatal("larger delta was not replaced by full")
	}
	for _, test := range []struct {
		base  int32
		delta int32
	}{{math.MaxInt32, 1}, {math.MinInt32, -1}} {
		record := DeltaPublicRecord{Generation: 1, BaseAge: 1, Mask: 1, State: PublicState{Position: [3]int32{test.delta}}}
		if _, err := ResolveDeltaPublic(record, PublicState{Position: [3]int32{test.base}}); err == nil {
			t.Fatal("overflow accepted")
		}
	}
}

func TestDeltaSnapshotPagesBudgetAndRoundTrip(t *testing.T) {
	own := OwnState{Slot: 127, Generation: math.MaxUint32, Position: [3]int32{math.MinInt32, math.MaxInt32, math.MinInt32}, Vertical: 8191, Grounded: true, Sequence: math.MaxUint16, HP: MaxHP, Ammo: MaxAmmo}
	state := PublicState{Position: own.Position, Yaw: 255, Pitch: 127, Alive: true, ADS: true, Reloading: true}
	var records [][]byte
	for slot := 0; slot < MaxWireSlots; slot++ {
		encoded, err := EncodeDeltaPublicRecord(byte(slot), math.MaxUint32, state, PublicState{}, 0, true, true)
		if err != nil {
			t.Fatal(err)
		}
		records = append(records, encoded)
	}
	pages := 0
	seen := [MaxWireSlots]bool{}
	for len(records) > 0 {
		payload, count, err := EncodeDeltaSnapshot(math.MaxUint32, 1000, 0, 7, math.MaxUint64, byte(pages), own, records)
		if err != nil {
			t.Fatal(err)
		}
		if count == 0 {
			t.Fatal("page made no progress")
		}
		if len(payload)+HeaderSize+6 > 1200 {
			t.Fatal("reliable wrapped snapshot exceeds budget")
		}
		decoded, err := DecodeDeltaSnapshot(payload)
		if err != nil {
			t.Fatal(err)
		}
		if decoded.Own != own {
			t.Fatal("own state changed")
		}
		if decoded.Page != byte(pages) {
			t.Fatal("page mismatch")
		}
		for _, record := range decoded.Players {
			if seen[record.Slot] {
				t.Fatal("slot repeated across pages")
			}
			seen[record.Slot] = true
			if record.State != state {
				t.Fatal("public state changed")
			}
		}
		records = records[count:]
		pages++
	}
	if pages != 3 {
		t.Fatalf("worst case needs %d pages, want 3", pages)
	}
	if _, _, err := EncodeDeltaSnapshot(1, 0, 0, 0, 1, SnapshotMaxPages, own, nil); err == nil {
		t.Fatal("out of range page accepted")
	}
}

func TestDeltaSnapshotRejectsMalformed(t *testing.T) {
	record, err := EncodeDeltaPublicRecord(0, 1, PublicState{Alive: true}, PublicState{}, 0, true, false)
	if err != nil {
		t.Fatal(err)
	}
	payload, _, err := EncodeDeltaSnapshot(42, 1000, 0, 0, 9, 0, OwnState{Generation: 1}, [][]byte{record})
	if err != nil {
		t.Fatal(err)
	}
	for length := 0; length < len(payload); length++ {
		if _, err := DecodeDeltaSnapshot(payload[:length]); err == nil {
			t.Fatalf("truncation %d accepted", length)
		}
	}
	mutations := []func([]byte){
		func(b []byte) { b[0] = 1 },
		func(b []byte) { b[1] = 0 },
		func(b []byte) { b[10] = 128 },
		func(b []byte) { b[12]-- },
		func(b []byte) { b[13] = 129 },
		func(b []byte) { clear(b[14:22]) },
		func(b []byte) { b[22] = SnapshotMaxPages },
		func(b []byte) { b[DeltaSnapshotHeaderSize+int(b[12])+1] = 0 },
		func(b []byte) { b[DeltaSnapshotHeaderSize+int(b[12])+2] = 4 },
		func(b []byte) { b[DeltaSnapshotHeaderSize+int(b[12])+2] = 0 },
		func(b []byte) { b[DeltaSnapshotHeaderSize+int(b[12])+3] = 128 },
	}
	for index, mutate := range mutations {
		invalid := bytes.Clone(payload)
		mutate(invalid)
		if _, err := DecodeDeltaSnapshot(invalid); err == nil {
			t.Fatalf("mutation %d accepted", index)
		}
	}
	if _, err := DecodeDeltaSnapshot(make([]byte, QuantizedPayloadBudget+1)); err == nil {
		t.Fatal("oversize accepted")
	}
	if _, _, err := EncodeDeltaSnapshot(1, 0, 0, 0, 1, 0, OwnState{Generation: 1}, [][]byte{record, record}); err == nil {
		t.Fatal("duplicate slot accepted")
	}
	// 不正な差分はページへの追加時点でも拒否する。
	for _, invalid := range [][]byte{
		{0, 1, 0, 0}, {0, 1, 61, 0}, {0, 1, 1, 4},
		{0, 1, 1, 2, 0, 0, 8}, {0, 0x81, 0, 1, 0},
	} {
		if _, _, err := EncodeDeltaSnapshot(1, 0, 0, 0, 1, 0, OwnState{Generation: 1}, [][]byte{invalid}); err == nil {
			t.Fatalf("invalid record accepted: %x", invalid)
		}
	}
}

func deltaCommandsForTest(count int) []byte {
	commands := make([]byte, 1+36*count)
	commands[0] = byte(count)
	for index := 0; index < count; index++ {
		entry := commands[1+36*index:]
		binary.BigEndian.PutUint32(entry, 2)
		binary.BigEndian.PutUint32(entry[4:], uint32(index+1))
	}
	return commands
}

func TestDeltaCommandAckRoundTripAndValidation(t *testing.T) {
	commands := deltaCommandsForTest(8)
	ack := SnapshotAck{StreamID: math.MaxUint64, Receipts: []SnapshotReceipt{{math.MaxUint32, 0}, {0, 1}, {1, 3}}}
	payload, err := AppendSnapshotAck(commands, ack)
	if err != nil {
		t.Fatal(err)
	}
	if len(payload) != 314 {
		t.Fatalf("maximum command body is %d bytes", len(payload))
	}
	if !bytes.Equal(commands, payload[:len(commands)]) {
		t.Fatal("legacy command prefix changed")
	}
	decoded, decodedAck, err := DecodeDeltaCommands(payload, 2)
	if err != nil {
		t.Fatal(err)
	}
	if len(decoded) != 8 {
		t.Fatal("command count changed")
	}
	if !reflect.DeepEqual(decodedAck, ack) {
		t.Fatal("ack mismatch")
	}
	if _, err := DecodeCommands(payload, 2); err == nil {
		t.Fatal("legacy accepted delta extension")
	}
	if _, _, err := DecodeDeltaCommands(payload, 3); err == nil {
		t.Fatal("authenticated client ID ignored")
	}
	for length := 0; length < len(payload); length++ {
		if _, _, err := DecodeDeltaCommands(payload[:length], 2); err == nil {
			t.Fatalf("truncated command %d accepted", length)
		}
	}
	for _, invalid := range []SnapshotAck{
		{StreamID: 1, Receipts: []SnapshotReceipt{{1, 4}}},
		{StreamID: 1, Receipts: []SnapshotReceipt{{1, 0}, {1, 0}}},
		{StreamID: 1, Receipts: make([]SnapshotReceipt, 4)},
		{Receipts: []SnapshotReceipt{{1, 0}}},
	} {
		if _, err := AppendSnapshotAck(commands, invalid); err == nil {
			t.Fatal("invalid ack accepted")
		}
	}
	empty, err := AppendSnapshotAck(deltaCommandsForTest(3), SnapshotAck{})
	if err != nil {
		t.Fatal(err)
	}
	if len(empty) != 119 {
		t.Fatal("3-input empty ack length changed")
	}
	if _, _, err := DecodeDeltaCommands(empty, 2); err != nil {
		t.Fatal("pre-handshake zero stream rejected", err)
	}
	for _, index := range []int{len(commands), len(commands) + 9, len(commands) + 14} {
		invalid := bytes.Clone(payload)
		invalid[index] = 255
		if _, _, err := DecodeDeltaCommands(invalid, 2); err == nil {
			t.Fatalf("invalid extension field %d accepted", index)
		}
	}
}

func TestDeltaJoinAckAndTickComparison(t *testing.T) {
	base, err := EncodeJoinAck(JoinAck{ClientID: 2, Name: "bot", ServerTick: 7, MapFingerprint: 123})
	if err != nil {
		t.Fatal(err)
	}
	payload, err := AppendDeltaJoinAck(base, math.MaxUint64)
	if err != nil {
		t.Fatal(err)
	}
	decoded, stream, err := SplitDeltaJoinAck(payload)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(decoded, base) {
		t.Fatal("join base changed")
	}
	if stream != math.MaxUint64 {
		t.Fatal("stream changed")
	}
	for length := 0; length < len(payload); length++ {
		if _, _, err := SplitDeltaJoinAck(payload[:length]); err == nil {
			t.Fatalf("truncated join ack %d accepted", length)
		}
	}
	if _, err := AppendDeltaJoinAck(base, 0); err == nil {
		t.Fatal("zero stream accepted")
	}
	clear(payload[len(base)+1:])
	if _, _, err := SplitDeltaJoinAck(payload); err == nil {
		t.Fatal("zero stream decoded")
	}
	for _, test := range []struct {
		a, b uint32
		want bool
	}{{0, math.MaxUint32, true}, {math.MaxUint32, 0, false}, {1, 0, true}, {7, 7, false}, {1 << 31, 0, false}, {0, 1 << 31, false}} {
		if TickAfter(test.a, test.b) != test.want {
			t.Fatalf("TickAfter(%d,%d)", test.a, test.b)
		}
	}
}

func TestDeltaSnapshotEventsFormatValidation(t *testing.T) {
	snapshot, _, err := EncodeDeltaSnapshot(7, 1000, 0, 0, 1, 0, OwnState{Generation: 1}, nil)
	if err != nil {
		t.Fatal(err)
	}
	shot, err := EncodeQuantizedTrace(Trace{ShotID: 2, ShooterID: 2, Tick: 7}, 0, 1)
	if err != nil {
		t.Fatal(err)
	}
	events := make([]CombatEvent, 128)
	for index := range events {
		events[index] = CombatEvent{Type: QuantizedShotTrace, Payload: shot}
	}
	payload, count, err := EncodeDeltaSnapshotEvents(snapshot, 7, events)
	if err != nil {
		t.Fatal(err)
	}
	if count == 0 {
		t.Fatal("no events fit")
	}
	if count >= len(events) {
		t.Fatal("bundle did not enforce budget")
	}
	if len(payload)+HeaderSize > 1200 {
		t.Fatal("bundle exceeds datagram budget")
	}
	inner, eventPayload, err := DecodeSnapshotEvents(payload)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(inner, snapshot) {
		t.Fatal("snapshot changed")
	}
	_, decodedEvents, err := DecodeCombatEvents(eventPayload)
	if err != nil {
		t.Fatal(err)
	}
	if len(decodedEvents) != count {
		t.Fatal("event count mismatch")
	}
	for length := 0; length < len(payload); length++ {
		if _, _, err := DecodeSnapshotEvents(payload[:length]); err == nil {
			t.Fatalf("truncated bundle %d accepted", length)
		}
	}
	payload[0] = SnapshotEventsFormat
	if _, _, err := DecodeSnapshotEvents(payload); err == nil {
		t.Fatal("legacy wrapper accepted delta snapshot")
	}
	if _, _, err := EncodeDeltaSnapshotEvents(snapshot, 8, events); err == nil {
		t.Fatal("mismatched bundle tick accepted")
	}
}
