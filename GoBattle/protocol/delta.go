// 差分スナップショットと受信確認の通信形式を担当するファイル。

package protocol

import (
	"encoding/binary"
	"math"
)

// SnapshotReceipt は一つの復元済みページ。tick全体の累積受領確認ではない。
type SnapshotReceipt struct {
	Tick uint32 // スナップショットのTick。
	Page byte   // そのTick内のページ番号（一つのTickを複数データグラムに分けたときの番号）。
}

// SnapshotAck は接続を識別するストリームIDと、復元できたページの個別確認をまとめる。
type SnapshotAck struct {
	StreamID uint64            // 確認対象の送信ストリームID。0 は未確立で、受領確認を含めない。
	Receipts []SnapshotReceipt // 復元できたページの一覧（最大 SnapshotAckEntriesPerCommand 件）。
}

// DeltaPublicRecord は完全状態または基準Tickからの差分を表す。Maskは更新された項目を示す。
type DeltaPublicRecord struct {
	Slot       byte        // 通信上のスロット番号。
	Generation uint32      // スロットの世代。スロット再利用時に別プレイヤーと区別する。
	Absolute   bool        // true なら基準なしの完全状態、false なら BaseAge 前の状態からの差分。
	BaseAge    uint32      // 差分の基準となる状態が何Tick前か（Absolute が false のときのみ有効）。
	Mask       byte        // 更新された項目のビット集合（DeltaPositionMask / DeltaPoseMask）。
	State      PublicState // 復元後の公開状態。
	Teleport   bool        // 瞬間移動（復活など）で補間せずに位置を切り替えるべきなら true。
}

// DeltaSnapshotData は差分スナップショット1ページ分の復号結果。
type DeltaSnapshotData struct {
	Tick, RemainingMS uint32              // Tick: スナップショットのTick、RemainingMS: 試合残り時間（未開始時はカウントダウン残り、ms）。
	Flags, Epoch      byte                // Flags: bit0=試合開始済み・bit1=試合終了、Epoch: 試合の世代番号（試合開始やリセットで進む）。
	StreamID          uint64              // このスナップショットを送った接続の送信ストリームID。
	Page              byte                // 同じTick内のページ番号。
	Own               OwnState            // 受信者本人の状態。
	Players           []DeltaPublicRecord // 可視範囲内の他プレイヤーの差分レコード。
}

// TickAfter は半周未満の範囲だけで使う。等値・ちょうど半周は新しいと見なさない。
func TickAfter(a, b uint32) bool { return int32(a-b) > 0 }

// validSnapshotAck は受領確認の件数・ページ番号・重複・ストリームIDの組み合わせが正しいかを返す。
func validSnapshotAck(ack SnapshotAck) bool {
	if len(ack.Receipts) > SnapshotAckEntriesPerCommand {
		return false // 1コマンドに載せられる件数を超えている。
	}
	if ack.StreamID == 0 {
		if len(ack.Receipts) != 0 {
			return false // ストリーム未確立（0）なのに確認が付いているのは矛盾。
		}
	}
	for index, receipt := range ack.Receipts {
		if receipt.Page >= SnapshotMaxPages {
			return false // 存在しないページ番号。
		}
		for _, previous := range ack.Receipts[:index] {
			if receipt == previous {
				return false // 同じページの重複した確認。
			}
		}
	}
	return true
}

// AppendSnapshotAck は入力束を変更せずコピーし、ACKを束の末尾へ一度だけ付ける。
func AppendSnapshotAck(commands []byte, ack SnapshotAck) ([]byte, error) {
	if len(commands) < 5 {
		return nil, ErrInput
	}
	clientID := binary.BigEndian.Uint32(commands[1:5])
	if _, err := DecodeCommands(commands, clientID); err != nil {
		return nil, err
	}
	if !validSnapshotAck(ack) {
		return nil, ErrInput
	}
	payload := append([]byte(nil), commands...)
	payload = append(payload, SnapshotAckExtensionFormat)
	payload = binary.BigEndian.AppendUint64(payload, ack.StreamID)
	payload = append(payload, byte(len(ack.Receipts)))
	for _, receipt := range ack.Receipts {
		payload = binary.BigEndian.AppendUint32(payload, receipt.Tick)
		payload = append(payload, receipt.Page)
	}
	return payload, nil
}

// DecodeDeltaCommands は全体の構文確認後に入力と独立したACKを返す。
// 入力Sequenceが古い場合の扱いと、ACKの送信履歴照合はサーバー側が行う。
func DecodeDeltaCommands(data []byte, clientID uint32) ([]Command, SnapshotAck, error) {
	if len(data) == 0 {
		return nil, SnapshotAck{}, ErrInput
	}
	count := int(data[0])
	if count < 1 {
		return nil, SnapshotAck{}, ErrInput
	}
	if count > 8 {
		return nil, SnapshotAck{}, ErrInput
	}
	inputSize := 1 + 36*count
	if len(data) < inputSize+SnapshotAckExtensionHeaderSize {
		return nil, SnapshotAck{}, ErrInput
	}
	extension := data[inputSize:]
	if extension[0] != SnapshotAckExtensionFormat {
		return nil, SnapshotAck{}, ErrInput
	}
	ackCount := int(extension[9])
	if ackCount > SnapshotAckEntriesPerCommand {
		return nil, SnapshotAck{}, ErrInput
	}
	if len(extension) != SnapshotAckExtensionHeaderSize+5*ackCount {
		return nil, SnapshotAck{}, ErrInput
	}
	ack := SnapshotAck{StreamID: binary.BigEndian.Uint64(extension[1:9])}
	for index := 0; index < ackCount; index++ {
		offset := SnapshotAckExtensionHeaderSize + 5*index
		ack.Receipts = append(ack.Receipts, SnapshotReceipt{
			Tick: binary.BigEndian.Uint32(extension[offset:]),
			Page: extension[offset+4],
		})
	}
	if !validSnapshotAck(ack) {
		return nil, SnapshotAck{}, ErrInput
	}
	commands, err := DecodeCommands(data[:inputSize], clientID)
	if err != nil {
		return nil, SnapshotAck{}, err
	}
	return commands, ack, nil
}

// validJoinAckBase は JoinAck 本文の長さ・ClientID・表示名が正しいかを返す（拡張部分は含まない）。
func validJoinAckBase(base []byte) bool {
	if len(base) < 18 {
		return false // 最小長（固定部17B＋名前1B以上）に満たない。
	}
	if len(base) != 17+int(base[8]) {
		return false // 名前の長さ欄と本文の長さが合わない。
	}
	if binary.BigEndian.Uint32(base[:4]) < 2 {
		return false // ClientID 0（無効）と 1（サーバー予約）はプレイヤーに割り当てない。
	}
	return validName(string(base[9:9+int(base[8])]), 80)
}

// AppendDeltaJoinAck は既存の参加応答に接続固有のストリームIDを付け、古い接続のACKと区別する。
func AppendDeltaJoinAck(base []byte, stream uint64) ([]byte, error) {
	if !validJoinAckBase(base) {
		return nil, ErrConnection
	}
	if stream == 0 {
		return nil, ErrConnection
	}
	payload := append([]byte(nil), base...)
	payload = append(payload, SnapshotHandshakeExtensionFormat)
	return binary.BigEndian.AppendUint64(payload, stream), nil
}

// SplitDeltaJoinAck は基本応答と拡張の長さ・形式・IDをまとめて検証してから分離する。
func SplitDeltaJoinAck(payload []byte) ([]byte, uint64, error) {
	if len(payload) < 18+SnapshotHandshakeExtensionSize {
		return nil, 0, ErrConnection
	}
	baseSize := 17 + int(payload[8])
	if len(payload) != baseSize+SnapshotHandshakeExtensionSize {
		return nil, 0, ErrConnection
	}
	base := payload[:baseSize]
	if !validJoinAckBase(base) {
		return nil, 0, ErrConnection
	}
	if payload[baseSize] != SnapshotHandshakeExtensionFormat {
		return nil, 0, ErrConnection
	}
	stream := binary.BigEndian.Uint64(payload[baseSize+1:])
	if stream == 0 {
		return nil, 0, ErrConnection
	}
	return base, stream, nil
}

// validDeltaState は角度が通信上のビット幅に収まっているかを返す。
func validDeltaState(state PublicState) bool {
	if state.Movement.transition() >= CrouchTicks || state.Movement.kind() > Sprinting || state.Yaw >= 1<<YawBits {
		return false // 水平角が通信上のビット幅に収まらない。
	}
	if state.Pitch >= 1<<PitchBits {
		return false // 垂直角が通信上のビット幅に収まらない。
	}
	return true
}

// appendDeltaRecord は他プレイヤー1人分の差分レコード（完全状態または差分）を符号化する。
func appendDeltaRecord(slot byte, generation uint32, state PublicState, age uint32, mask byte, full, teleport bool) []byte {
	first := slot
	if full {
		first |= 128
	}
	encoded := AppendVarint([]byte{first}, generation)
	if !full {
		encoded = AppendVarint(encoded, age)
	}
	encoded = append(encoded, mask)
	if mask&DeltaPoseMask != 0 {
		encoded = appendPose(encoded, state, teleport)
	}
	if mask&DeltaPositionMask != 0 {
		for _, coordinate := range state.Position {
			encoded = AppendSigned(encoded, coordinate)
		}
	}
	return encoded
}

// EncodeDeltaPublicRecord は丸め済み整数だけを比較する。
// COPYも明示し、ACK前に送った別状態から基準値へ戻る変化を失わない。
func EncodeDeltaPublicRecord(slot byte, generation uint32, current, base PublicState, age uint32, full, teleport bool) ([]byte, error) {
	if slot >= MaxWireSlots {
		return nil, ErrQuantized
	}
	if generation == 0 {
		return nil, ErrQuantized
	}
	if !validDeltaState(current) {
		return nil, ErrQuantized
	}
	if teleport {
		full = true
	}
	absolute := appendDeltaRecord(slot, generation, current, 0, DeltaPositionMask|DeltaPoseMask, true, teleport)
	if full {
		return absolute, nil
	}
	if age == 0 {
		return nil, ErrQuantized
	}
	if age > SnapshotBaselineMaxAgeTicks {
		return nil, ErrQuantized
	}
	if !validDeltaState(base) {
		return nil, ErrQuantized
	}
	mask := byte(0)
	difference := current
	if current.Position != base.Position {
		mask |= DeltaPositionMask
		for axis := range difference.Position {
			coordinate := int64(current.Position[axis]) - int64(base.Position[axis])
			if coordinate < math.MinInt32 {
				return absolute, nil
			}
			if coordinate > math.MaxInt32 {
				return absolute, nil
			}
			difference.Position[axis] = int32(coordinate)
		}
	}
	// 位置を除いた構造体の比較で、姿勢グループの各boolも同じ規則で扱う。
	currentPose, basePose := current, base
	currentPose.Position, basePose.Position = [3]int32{}, [3]int32{}
	if currentPose != basePose {
		mask |= DeltaPoseMask
	}
	delta := appendDeltaRecord(slot, generation, difference, age, mask, false, false)
	// 差分の方が小さくならない場合は、復元時に基準を必要としない完全状態を送る。
	if len(delta) >= len(absolute) {
		return absolute, nil
	}
	return delta, nil
}

// readDeltaPublic は他プレイヤー1人分の差分レコードを読む。不正な値は reader.err に記録する。
func readDeltaPublic(reader *quantReader, yawBits, pitchBits byte) DeltaPublicRecord {
	first := reader.bytes(1)[0]
	record := DeltaPublicRecord{Slot: first & 127, Absolute: first&128 != 0, Generation: reader.varint()}
	if record.Generation == 0 {
		reader.err = ErrQuantized
	}
	if !record.Absolute {
		record.BaseAge = reader.varint()
		if record.BaseAge == 0 {
			reader.err = ErrQuantized
		}
		if record.BaseAge > SnapshotBaselineMaxAgeTicks {
			reader.err = ErrQuantized
		}
	}
	record.Mask = reader.bytes(1)[0]
	if record.Mask & ^byte(DeltaPositionMask|DeltaPoseMask) != 0 {
		reader.err = ErrQuantized
	}
	if record.Absolute {
		if record.Mask != DeltaPositionMask|DeltaPoseMask {
			reader.err = ErrQuantized
		}
	}
	if record.Mask&DeltaPoseMask != 0 {
		record.State, record.Teleport = readPose(reader, yawBits, pitchBits)
		if !record.Absolute {
			if record.Teleport {
				reader.err = ErrQuantized
			}
		}
	}
	if record.Mask&DeltaPositionMask != 0 {
		for axis := range record.State.Position {
			record.State.Position[axis] = reader.signed()
		}
	}
	return record
}

// ResolveDeltaPublic は指定済み基準への整数復元だけを行う。
// 世代・可視区間・基準tick・接続StreamIDの照合は履歴を所有する呼出元の責務。
func ResolveDeltaPublic(record DeltaPublicRecord, base PublicState) (PublicState, error) {
	if record.Slot >= MaxWireSlots {
		return PublicState{}, ErrQuantized
	}
	if record.Generation == 0 {
		return PublicState{}, ErrQuantized
	}
	if record.Mask & ^byte(DeltaPositionMask|DeltaPoseMask) != 0 {
		return PublicState{}, ErrQuantized
	}
	if record.Absolute {
		if record.Mask != DeltaPositionMask|DeltaPoseMask {
			return PublicState{}, ErrQuantized
		}
		return record.State, nil
	}
	if record.Teleport {
		return PublicState{}, ErrQuantized
	}
	if record.BaseAge == 0 {
		return PublicState{}, ErrQuantized
	}
	if record.BaseAge > SnapshotBaselineMaxAgeTicks {
		return PublicState{}, ErrQuantized
	}
	state := base
	if record.Mask&DeltaPoseMask != 0 {
		state = record.State
		state.Position = base.Position
	}
	if record.Mask&DeltaPositionMask != 0 {
		for axis := range state.Position {
			coordinate := int64(base.Position[axis]) + int64(record.State.Position[axis])
			if coordinate < math.MinInt32 {
				return PublicState{}, ErrQuantized
			}
			if coordinate > math.MaxInt32 {
				return PublicState{}, ErrQuantized
			}
			state.Position[axis] = int32(coordinate)
		}
	}
	return state, nil
}

// decodeDeltaOwn は差分スナップショット内の本人状態を復号する。
func decodeDeltaOwn(data []byte) (OwnState, error) {
	reader := quantReader{data: data}
	first := reader.bytes(1)[0]
	own := OwnState{Slot: first & 127, Grounded: first&128 != 0, Generation: reader.varint()}
	for axis := range own.Position {
		own.Position[axis] = reader.signed()
	}
	packed := binary.BigEndian.Uint32(reader.bytes(4))
	own.Vertical = uint16(packed >> (HPBits + AmmoBits))
	own.HP = uint16((packed >> AmmoBits) & ((1 << HPBits) - 1))
	own.Ammo = uint16(packed & ((1 << AmmoBits) - 1))
	own.Sequence = binary.BigEndian.Uint16(reader.bytes(2))
	if !reader.done() {
		return OwnState{}, ErrQuantized
	}
	if own.Generation == 0 {
		return OwnState{}, ErrQuantized
	}
	if packed>>25 != 0 {
		return OwnState{}, ErrQuantized
	}
	if own.HP > MaxHP {
		return OwnState{}, ErrQuantized
	}
	if own.Ammo > MaxAmmo {
		return OwnState{}, ErrQuantized
	}
	return own, nil
}

// EncodeDeltaSnapshot は本人の状態を必ず含め、予算に収まる公開レコードを先頭から詰める。
// 返す件数を使い、呼び出し元が残りを次ページに回せる。
func EncodeDeltaSnapshot(tick, remaining uint32, flags, epoch byte, stream uint64, page byte, own OwnState, records [][]byte) ([]byte, int, error) {
	if stream == 0 {
		return nil, 0, ErrQuantized
	}
	if page >= SnapshotMaxPages {
		return nil, 0, ErrQuantized
	}
	if !validSnapshotFlags(flags) {
		return nil, 0, ErrQuantized
	}
	ownBytes, err := EncodeOwn(own)
	if err != nil {
		return nil, 0, err
	}
	encoded := []byte{DeltaSnapshotFormat, byte(YawBits<<4 | PitchBits)}
	encoded = binary.BigEndian.AppendUint32(encoded, tick)
	encoded = binary.BigEndian.AppendUint32(encoded, remaining)
	encoded = append(encoded, flags, epoch, byte(len(ownBytes)), 0)
	encoded = binary.BigEndian.AppendUint64(encoded, stream)
	encoded = append(encoded, page)
	encoded = append(encoded, ownBytes...)
	count := 0
	seen := [MaxWireSlots]bool{}
	for _, record := range records {
		if count == MaxWireSlots {
			break
		}
		if len(encoded)+len(record) > QuantizedPayloadBudget {
			break
		}
		reader := quantReader{data: record}
		decoded := readDeltaPublic(&reader, YawBits, PitchBits)
		if !reader.done() {
			return nil, 0, ErrQuantized
		}
		if seen[decoded.Slot] {
			return nil, 0, ErrQuantized
		}
		seen[decoded.Slot] = true
		encoded = append(encoded, record...)
		count++
	}
	encoded[13] = byte(count)
	return encoded, count, nil
}

// DecodeDeltaSnapshot はヘッダーと全レコードを検証し、データの欠落・重複・余分なバイトがあれば全体を拒否する。
func DecodeDeltaSnapshot(data []byte) (DeltaSnapshotData, error) {
	if len(data) > QuantizedPayloadBudget {
		return DeltaSnapshotData{}, ErrQuantized
	}
	reader := quantReader{data: data}
	header := reader.bytes(DeltaSnapshotHeaderSize)
	if header[0] != DeltaSnapshotFormat {
		return DeltaSnapshotData{}, ErrQuantized
	}
	if header[1]>>4 < 8 {
		return DeltaSnapshotData{}, ErrQuantized
	}
	if header[1]>>4 > 10 {
		return DeltaSnapshotData{}, ErrQuantized
	}
	if header[1]&15 != PitchBits {
		return DeltaSnapshotData{}, ErrQuantized
	}
	if !validSnapshotFlags(header[10]) {
		return DeltaSnapshotData{}, ErrQuantized
	}
	if header[13] > MaxWireSlots {
		return DeltaSnapshotData{}, ErrQuantized
	}
	result := DeltaSnapshotData{Tick: binary.BigEndian.Uint32(header[2:]), RemainingMS: binary.BigEndian.Uint32(header[6:]),
		Flags: header[10], Epoch: header[11], StreamID: binary.BigEndian.Uint64(header[14:]), Page: header[22]}
	if result.StreamID == 0 {
		return DeltaSnapshotData{}, ErrQuantized
	}
	if result.Page >= SnapshotMaxPages {
		return DeltaSnapshotData{}, ErrQuantized
	}
	own, err := decodeDeltaOwn(reader.bytes(int(header[12])))
	if err != nil {
		return DeltaSnapshotData{}, err
	}
	result.Own = own
	seen := [MaxWireSlots]bool{}
	for index := 0; index < int(header[13]); index++ {
		record := readDeltaPublic(&reader, header[1]>>4, header[1]&15)
		if seen[record.Slot] {
			return DeltaSnapshotData{}, ErrQuantized
		}
		seen[record.Slot] = true
		result.Players = append(result.Players, record)
	}
	if !reader.done() {
		return DeltaSnapshotData{}, ErrQuantized
	}
	return result, nil
}
