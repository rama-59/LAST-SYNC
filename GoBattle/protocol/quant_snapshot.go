// 量子化された可視定義とスナップショットの通信形式を担当するファイル。

package protocol

import "encoding/binary"

// SlotDefinition は通信上のスロットをプレイヤーと世代に対応付け、適用開始Tickと初期姿勢を伝える。
type SlotDefinition struct {
	Scoped             bool        // 範囲指定の定義（EffectiveTick を持つ形式）なら true。
	EffectiveTick      uint32      // この定義を適用し始めるTick。
	Slot               byte        // 通信上のスロット番号。
	Generation         uint32      // スロットの世代。
	Active             bool        // スロットが使用中なら true、解放なら false。
	ClientID, ObjectID uint32      // 割り当てるプレイヤーのクライアントIDとオブジェクトID。
	Anchor             PublicState // 初回表示用の公開状態。差分の基準には使わない。
}

// appendPose は通常3バイト。屈伸の途中だけ最上位ビットを立て、進行度を1バイト追記する。
func appendPose(data []byte, state PublicState, teleport bool) []byte {
	flags := uint32(0)
	if state.Alive {
		flags |= 1
	}
	if state.ADS {
		flags |= 2
	}
	if state.Reloading {
		flags |= 4
	}
	if teleport {
		flags |= 8
	}
	packed := uint32(state.Yaw)<<(PitchBits+4) | uint32(state.Pitch)<<4 | flags
	// Yaw 最大10ビットの上に姿勢を置き、従来の3バイト幅を維持する。
	if state.Movement.kind() == Crouching {
		packed |= 1 << 21
	}
	if state.Movement.kind() == Sprinting {
		packed |= 1 << 22
	}
	if state.Movement.transition() != 0 {
		packed |= 1 << 23
	}
	data = append(data, byte(packed>>16), byte(packed>>8), byte(packed))
	if state.Movement.transition() != 0 {
		data = append(data, state.Movement.transition())
	}
	return data
}

// readPose は appendPose が詰めた可変長データから姿勢と状態フラグを読み、瞬間移動フラグも返す。
func readPose(reader *quantReader, yawBits, pitchBits byte) (PublicState, bool) {
	data := reader.bytes(3)
	packed := uint32(data[0])<<16 | uint32(data[1])<<8 | uint32(data[2])
	var step byte
	if packed&(1<<23) != 0 {
		packed &^= 1 << 23
		step = reader.bytes(1)[0]
		if step == 0 || step >= CrouchTicks {
			reader.err = ErrQuantized
		}
	}
	mode := MovementMode((packed >> 21) & 3)
	packed &^= 3 << 21
	if mode > Sprinting || packed>>(yawBits+pitchBits+4) != 0 {
		reader.err = ErrQuantized
	}
	state := PublicState{Movement: mode.withTransition(step), Yaw: uint16(packed >> (pitchBits + 4)), Pitch: uint16((packed >> 4) & ((1 << pitchBits) - 1)), Alive: packed&1 != 0, ADS: packed&2 != 0, Reloading: packed&4 != 0}
	return state, packed&8 != 0
}

// EncodeVisibilityDefinitions は可視範囲の定義を送信形式へ変換し、重複やサイズ超過を拒否する。
func EncodeVisibilityDefinitions(definitions []SlotDefinition) ([]byte, error) {
	return encodeSlotDefinitions(definitions, VisibilityDefinitionFormat)
}

// EncodeCurrentVisibilityDefinitions は対応を通知した接続に、送信時の公開姿勢を含む定義を作る。
func EncodeCurrentVisibilityDefinitions(definitions []SlotDefinition) ([]byte, error) {
	return encodeSlotDefinitions(definitions, CurrentAnchorFormat)
}

// encodeSlotDefinitions はスロット定義の一覧を符号化する。重複やサイズ超過はエラー。
func encodeSlotDefinitions(definitions []SlotDefinition, format byte) ([]byte, error) {
	if len(definitions) == 0 || len(definitions) > MaxWireSlots {
		return nil, ErrQuantized
	}
	data := []byte{format, byte(len(definitions)), byte(YawBits<<4 | PitchBits)}
	seen := [MaxWireSlots]bool{}
	for _, definition := range definitions {
		if definition.Slot >= MaxWireSlots || definition.Generation == 0 || seen[definition.Slot] {
			return nil, ErrQuantized
		}
		seen[definition.Slot] = true
		first := definition.Slot
		if definition.Active {
			first |= 128
		}
		data = AppendVarint(append(data, first), definition.Generation)
		data = binary.BigEndian.AppendUint32(data, definition.EffectiveTick)
		if definition.Active {
			if definition.ClientID < 2 || definition.ObjectID == 0 {
				return nil, ErrQuantized
			}
			if !validDeltaState(definition.Anchor) {
				return nil, ErrQuantized
			}
			data = binary.BigEndian.AppendUint32(data, definition.ClientID)
			data = binary.BigEndian.AppendUint32(data, definition.ObjectID)
			data = appendPose(data, definition.Anchor, false)
			for _, coordinate := range definition.Anchor.Position {
				data = AppendSigned(data, coordinate)
			}
		}
	}
	if len(data) > QuantizedPayloadBudget {
		return nil, ErrQuantized
	}
	return data, nil
}

// DecodeSlotDefinitions は定義全体を検証する。途中の要素が読めても余分なデータや不正な要素があれば返さない。
func DecodeSlotDefinitions(data []byte) ([]SlotDefinition, error) {
	if len(data) > QuantizedPayloadBudget {
		return nil, ErrQuantized
	}
	reader := quantReader{data: data}
	header := reader.bytes(3)
	if header[0] != VisibilityDefinitionFormat && header[0] != CurrentAnchorFormat {
		return nil, ErrQuantized
	}
	if header[1] == 0 || header[1] > MaxWireSlots || header[2]>>4 < 8 || header[2]>>4 > 10 || header[2]&15 != PitchBits {
		return nil, ErrQuantized
	}
	definitions := make([]SlotDefinition, 0, int(header[1]))
	seen := [MaxWireSlots]bool{}
	for i := 0; i < int(header[1]); i++ {
		first := reader.bytes(1)[0]
		d := SlotDefinition{Slot: first & 127, Active: first&128 != 0, Generation: reader.varint()}
		d.Scoped = true
		d.EffectiveTick = binary.BigEndian.Uint32(reader.bytes(4))
		if d.Generation == 0 || seen[d.Slot] {
			return nil, ErrQuantized
		}
		seen[d.Slot] = true
		if d.Active {
			d.ClientID = binary.BigEndian.Uint32(reader.bytes(4))
			d.ObjectID = binary.BigEndian.Uint32(reader.bytes(4))
			d.Anchor, _ = readPose(&reader, header[2]>>4, header[2]&15)
			for axis := range d.Anchor.Position {
				d.Anchor.Position[axis] = reader.signed()
			}
			if d.ClientID < 2 || d.ObjectID == 0 {
				return nil, ErrQuantized
			}
		}
		definitions = append(definitions, d)
	}
	if !reader.done() {
		return nil, ErrQuantized
	}
	return definitions, nil
}

// EncodeOwn は本人の状態を可変長位置と固定幅の速度・HP・弾数にまとめる。
func EncodeOwn(own OwnState) ([]byte, error) {
	if own.Slot >= MaxWireSlots || own.Generation == 0 || own.Vertical >= 1<<VerticalBits || own.HP > MaxHP || own.Ammo > MaxAmmo {
		return nil, ErrQuantized
	}
	first := own.Slot
	if own.Grounded {
		first |= 128
	}
	data := AppendVarint([]byte{first}, own.Generation)
	for _, coordinate := range own.Position {
		data = AppendSigned(data, coordinate)
	}
	packed := uint32(own.Vertical)<<(HPBits+AmmoBits) | uint32(own.HP)<<AmmoBits | uint32(own.Ammo)
	data = binary.BigEndian.AppendUint32(data, packed)
	return binary.BigEndian.AppendUint16(data, own.Sequence), nil
}

// validSnapshotFlags は未定義ビットと、終了状態に関するフラグの不正な組み合わせを拒否する。
func validSnapshotFlags(flags byte) bool {
	if flags&^byte(7) != 0 {
		return false // 未定義のビット（bit3 以上）が立っている。
	}
	if flags&2 != 0 {
		if flags&1 == 0 {
			return false // 試合終了なのに開始済みでないのは矛盾。
		}
		if flags&4 != 0 {
			return false // 試合終了と bit2 は同時に立たない。
		}
	}
	if flags&4 != 0 {
		if flags&1 == 0 {
			return false // bit2 は試合開始後にしか立たない。
		}
	}
	return true
}
