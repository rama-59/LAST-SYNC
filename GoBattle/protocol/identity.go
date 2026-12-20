package protocol

import "encoding/binary"

// PlayerIdentityRecord は低頻度に配信する表示名。スロットの再利用を世代とClientIDで区別する。
type PlayerIdentityRecord struct {
	Slot                 byte   // 通信上のスロット番号。
	Generation, ClientID uint32 // Generation: スロットの世代、ClientID: そのスロットを使うプレイヤーのID。
	Name                 string // 表示名。
}

// EncodePlayerIdentities は接続ストリームに属する表示名をReliable本文へ符号化する。
func EncodePlayerIdentities(stream uint64, tick uint32, identities []PlayerIdentityRecord) ([]byte, error) {
	if stream == 0 || len(identities) == 0 || len(identities) > MaxWireSlots {
		return nil, ErrQuantized
	}
	data := binary.BigEndian.AppendUint64([]byte{1, byte(len(identities))}, stream)
	data = binary.BigEndian.AppendUint32(data, tick)
	seen := [MaxWireSlots]bool{}
	for _, identity := range identities {
		if identity.Slot >= MaxWireSlots || seen[identity.Slot] || identity.Generation == 0 || identity.ClientID < 2 || !validName(identity.Name, 80) {
			return nil, ErrQuantized
		}
		seen[identity.Slot] = true
		data = AppendVarint(append(data, identity.Slot), identity.Generation)
		data = binary.BigEndian.AppendUint32(data, identity.ClientID)
		data = append(data, byte(len(identity.Name)))
		data = append(data, identity.Name...)
	}
	if len(data) > QuantizedPayloadBudget {
		return nil, ErrQuantized
	}
	return data, nil
}

// DecodePlayerIdentities は全件を検証し、途中切れや不正UTF-8を一括して拒否する。
func DecodePlayerIdentities(data []byte) (uint64, uint32, []PlayerIdentityRecord, error) {
	if len(data) < 14 || len(data) > QuantizedPayloadBudget || data[0] != 1 || data[1] == 0 || data[1] > MaxWireSlots {
		return 0, 0, nil, ErrQuantized
	}
	reader := quantReader{data: data}
	header := reader.bytes(14)
	stream := binary.BigEndian.Uint64(header[2:10])
	if stream == 0 {
		return 0, 0, nil, ErrQuantized
	}
	identities := make([]PlayerIdentityRecord, 0, int(header[1]))
	seen := [MaxWireSlots]bool{}
	for i := 0; i < int(header[1]); i++ {
		identity := PlayerIdentityRecord{Slot: reader.bytes(1)[0], Generation: reader.varint(), ClientID: binary.BigEndian.Uint32(reader.bytes(4))}
		size := int(reader.bytes(1)[0])
		identity.Name = string(reader.bytes(size))
		if identity.Slot >= MaxWireSlots || seen[identity.Slot] || identity.Generation == 0 || identity.ClientID < 2 || !validName(identity.Name, 80) {
			return 0, 0, nil, ErrQuantized
		}
		seen[identity.Slot] = true
		identities = append(identities, identity)
	}
	if !reader.done() {
		return 0, 0, nil, ErrQuantized
	}
	return stream, binary.BigEndian.Uint32(header[10:14]), identities, nil
}
