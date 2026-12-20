// 量子化されたプレイヤーの識別情報の符号化と復号を担当するファイル。

package protocol

import "encoding/binary"

// PlayerMeta は位置とは別に送るスコアと戦闘状態。ClientIDで可視範囲外のプレイヤーも識別する。
type PlayerMeta struct {
	ClientID                   uint32 // プレイヤーのクライアントID。
	Slot                       byte   // 通信上のスロット番号。
	Generation                 uint32 // スロットの世代。
	Kills, Deaths              uint16 // キル数・デス数。
	Winner, Reloading, Dead    bool   // 勝者か、リロード中か、死亡中か。
	ReloadStartTick, DeathTick uint32 // リロード開始Tick・死亡したTick。
}

// AOI外のスコアもClientIDで扱い、位置基準の全員通知を必要としない。
func EncodeIdentifiedMetadata(tick uint32, states []PlayerMeta) ([]byte, error) {
	return encodePlayerMetadata(tick, states)
}

// encodePlayerMetadata はプレイヤーのスコア・戦闘状態の一覧を符号化する。
func encodePlayerMetadata(tick uint32, states []PlayerMeta) ([]byte, error) {
	if len(states) == 0 || len(states) > MaxWireSlots {
		return nil, ErrQuantized
	}
	data := binary.BigEndian.AppendUint32([]byte{IdentifiedMetadataFormat, byte(len(states))}, tick)
	seen := [MaxWireSlots]bool{}
	for _, state := range states {
		if state.Slot >= MaxWireSlots || state.Generation == 0 || seen[state.Slot] {
			return nil, ErrQuantized
		}
		seen[state.Slot] = true
		data = AppendVarint(append(data, state.Slot), state.Generation)
		{
			if state.ClientID < 2 {
				return nil, ErrQuantized
			}
			data = binary.BigEndian.AppendUint32(data, state.ClientID)
		}
		data = binary.BigEndian.AppendUint16(data, state.Kills)
		data = binary.BigEndian.AppendUint16(data, state.Deaths)
		flags := byte(0)
		if state.Winner {
			flags |= 1
		}
		if state.Reloading {
			flags |= 2
		}
		if state.Dead {
			flags |= 4
		}
		data = append(data, flags)
		data = binary.BigEndian.AppendUint32(data, state.ReloadStartTick)
		data = binary.BigEndian.AppendUint32(data, state.DeathTick)
	}
	if len(data) > QuantizedPayloadBudget {
		return nil, ErrQuantized
	}
	return data, nil
}

// DecodePlayerMetadata は世代・重複・フラグ・終端を検証し、不完全な一覧を返さない。
func DecodePlayerMetadata(data []byte) (uint32, []PlayerMeta, error) {
	if len(data) > QuantizedPayloadBudget {
		return 0, nil, ErrQuantized
	}
	reader := quantReader{data: data}
	header := reader.bytes(6)
	if header[0] != IdentifiedMetadataFormat {
		return 0, nil, ErrQuantized
	}
	if header[1] == 0 || header[1] > MaxWireSlots {
		return 0, nil, ErrQuantized
	}
	states := make([]PlayerMeta, 0, int(header[1]))
	seen := [MaxWireSlots]bool{}
	for i := 0; i < int(header[1]); i++ {
		s := PlayerMeta{Slot: reader.bytes(1)[0], Generation: reader.varint()}
		{
			s.ClientID = binary.BigEndian.Uint32(reader.bytes(4))
			if s.ClientID < 2 {
				return 0, nil, ErrQuantized
			}
		}
		if s.Slot >= MaxWireSlots || s.Generation == 0 || seen[s.Slot] {
			return 0, nil, ErrQuantized
		}
		seen[s.Slot] = true
		s.Kills = binary.BigEndian.Uint16(reader.bytes(2))
		s.Deaths = binary.BigEndian.Uint16(reader.bytes(2))
		flags := reader.bytes(1)[0]
		if flags&^byte(7) != 0 {
			return 0, nil, ErrQuantized
		}
		s.Winner = flags&1 != 0
		s.Reloading = flags&2 != 0
		s.Dead = flags&4 != 0
		s.ReloadStartTick = binary.BigEndian.Uint32(reader.bytes(4))
		s.DeathTick = binary.BigEndian.Uint32(reader.bytes(4))
		states = append(states, s)
	}
	if !reader.done() {
		return 0, nil, ErrQuantized
	}
	return binary.BigEndian.Uint32(header[2:]), states, nil
}
