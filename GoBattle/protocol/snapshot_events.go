// スナップショットに付随するイベントの符号化と復号を担当するファイル。

package protocol

import "encoding/binary"

// Snapshotを優先して詰め、完全なTraceが一つも入らなければ通常Snapshotへ戻す。
func encodeSnapshotEvents(snapshot []byte, tick uint32, events []CombatEvent) ([]byte, int, error) {
	limit := MaxEventDatagram - HeaderSize - SnapshotEventsHeaderSize - len(snapshot)
	bundle, count, err := EncodeCombatEventsLimit(tick, events, limit)
	if err != nil {
		return nil, 0, err
	}
	if count == 0 {
		return nil, 0, nil
	}
	data := []byte{DeltaSnapshotEventsFormat}
	data = binary.BigEndian.AppendUint16(data, uint16(len(snapshot)))
	data = append(data, snapshot...)
	return append(data, bundle...), count, nil
}

// デルタ版の包みはformatを分け、旧版を同じ本文として誤復号させない。
func EncodeDeltaSnapshotEvents(snapshot []byte, tick uint32, events []CombatEvent) ([]byte, int, error) {
	state, err := DecodeDeltaSnapshot(snapshot)
	if err != nil {
		return nil, 0, err
	}
	if state.Tick != tick {
		return nil, 0, ErrPacket
	}
	payload, count, err := encodeSnapshotEvents(snapshot, tick, events)
	if err != nil {
		return nil, 0, err
	}
	if count != 0 {
		payload[0] = DeltaSnapshotEventsFormat
	}
	return payload, count, nil
}

// 両方の本文が検証できるまで、どちらの状態も適用しない。
func DecodeSnapshotEvents(data []byte) ([]byte, []byte, error) {
	if len(data) < SnapshotEventsHeaderSize {
		return nil, nil, ErrPacket
	}
	if len(data)+HeaderSize > MaxEventDatagram {
		return nil, nil, ErrPacket
	}
	size := int(binary.BigEndian.Uint16(data[1:3]))
	if size > len(data)-SnapshotEventsHeaderSize {
		return nil, nil, ErrPacket
	}
	snapshot := data[SnapshotEventsHeaderSize : SnapshotEventsHeaderSize+size]
	var snapshotTick uint32
	switch data[0] {
	case DeltaSnapshotEventsFormat:
		state, err := DecodeDeltaSnapshot(snapshot)
		if err != nil {
			return nil, nil, err
		}
		snapshotTick = state.Tick
	default:
		return nil, nil, ErrPacket
	}
	events := data[SnapshotEventsHeaderSize+size:]
	tick, _, err := DecodeCombatEvents(events)
	if err != nil {
		return nil, nil, err
	}
	if snapshotTick != tick {
		return nil, nil, ErrPacket
	}
	return snapshot, events, nil
}
