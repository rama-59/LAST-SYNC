// 量子化された射撃軌跡の符号化と復号を担当するファイル。

package protocol

import "encoding/binary"

// QuantizedTrace は量子化して送る一発分の弾道。
type QuantizedTrace struct {
	Slot                     byte     // 射撃者のスロット番号。
	Generation, ShotID, Tick uint32   // Generation: スロットの世代、ShotID: 射撃の通し番号、Tick: 射撃したTick。
	Origin, Endpoint         [3]int32 // 弾道の始点と終点（量子化座標）。
	Kind                     byte     // 弾道の種類（0=最大射程まで届いたミス、1=壁に命中、2=プレイヤーに命中）。
}

// Snapshotの20Hz姿勢は射撃tickの巻き戻し姿勢とは限らない。
// 始点を量子化して残し、方向は始点→確定終点から復元する。
func EncodeQuantizedTrace(trace Trace, slot byte, generation uint32) ([]byte, error) {
	if !trace.valid() || slot >= MaxWireSlots || generation == 0 {
		return nil, ErrQuantized
	}
	origin, err := QuantizePosition(trace.Origin, PositionStepPublic)
	if err != nil {
		return nil, err
	}
	endpoint, err := QuantizePosition(trace.Endpoint, PositionStepPublic)
	if err != nil {
		return nil, err
	}
	first := slot | ((trace.Kind & 1) << 7)
	data := AppendVarint([]byte{first}, generation)
	data = binary.BigEndian.AppendUint32(data, trace.ShotID)
	// Tickの下位へKind上位bitを詰める。絶対tickを残すので束の後付け時刻に依存しない。
	data = binary.AppendUvarint(data, uint64(trace.Tick)<<1|uint64(trace.Kind>>1))
	for _, coordinate := range origin {
		data = AppendSigned(data, coordinate)
	}
	for axis := range endpoint {
		data = AppendSigned(data, endpoint[axis]-origin[axis])
	}
	return data, nil
}

// DecodeQuantizedTrace は量子化された弾道1件を復号する。
func DecodeQuantizedTrace(data []byte) (QuantizedTrace, error) {
	reader := quantReader{data: data}
	first := reader.bytes(1)[0]
	trace := QuantizedTrace{Slot: first & 127, Generation: reader.varint(), ShotID: binary.BigEndian.Uint32(reader.bytes(4))}
	if reader.err != nil {
		return QuantizedTrace{}, ErrQuantized
	}
	key, count := binary.Uvarint(reader.data[reader.offset:])
	if count <= 0 || key > (1<<33)-1 || count != len(binary.AppendUvarint(nil, key)) {
		return QuantizedTrace{}, ErrQuantized
	}
	reader.offset += count
	trace.Tick = uint32(key >> 1)
	trace.Kind = (first >> 7) | byte(key&1)<<1
	if trace.Kind > 2 || trace.Generation == 0 || trace.ShotID == 0 {
		return QuantizedTrace{}, ErrQuantized
	}
	for axis := range trace.Origin {
		trace.Origin[axis] = reader.signed()
	}
	var squared int64
	for axis := range trace.Endpoint {
		delta := reader.signed()
		if delta < -QuantizedTraceMaxCentimeters || delta > QuantizedTraceMaxCentimeters {
			return QuantizedTrace{}, ErrQuantized
		}
		value := int64(trace.Origin[axis]) + int64(delta)
		if value < -2147483648 || value > 2147483647 {
			return QuantizedTrace{}, ErrQuantized
		}
		trace.Endpoint[axis] = int32(value)
		squared += int64(delta) * int64(delta)
	}
	if !reader.done() || squared > QuantizedTraceMaxCentimeters*QuantizedTraceMaxCentimeters {
		return QuantizedTrace{}, ErrQuantized
	}
	return trace, nil
}
