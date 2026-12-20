// 戦闘イベントの符号化、復号と入力検証を担当するファイル。

package protocol

import "encoding/binary"

// EventBatchFormatVersion は CombatEvents 本文の形式番号。
const EventBatchFormatVersion = 1

// EventBatchHeaderSize は CombatEvents 本文の固定ヘッダー長（byte）。
const EventBatchHeaderSize = 6

// EventEntryHeaderSize は束ねた各イベントの見出し長（種別1B＋本文長2B）。
const EventEntryHeaderSize = 3
const MaxEventDatagram = 1200  // 外側5Bも含む。IP/UDPヘッダーは含まない。
const CombatEventRadius = 70.0 // 距離の単位はシミュレーションの座標単位（m想定）。
// MaxQueuedCombatEvents は一接続が送信待ちとして保持できる戦闘イベント数の上限。
const MaxQueuedCombatEvents = 128
const CombatEventIntervalTicks = 3 // 60Hzで20Hz。Snapshotの設定とは独立。

// CombatEvent は CombatEvents に束ねて送る一件の戦闘イベント。
type CombatEvent struct {
	Type    PacketType // イベントの種別（ProjectileSpawn・DamageApplied など）。
	Payload []byte     // 種別ごとに符号化済みの本文。共有して読み取り専用で扱う。
}

// EncodeCombatEvents は収まる先頭だけを詰める。残りは所有者のキューへ残す。
// 本文は共有したまま読み取り専用で扱い、送信バッファへコピーする。
func EncodeCombatEvents(tick uint32, events []CombatEvent) ([]byte, int, error) {
	return EncodeCombatEventsLimit(tick, events, MaxEventDatagram-HeaderSize)
}

// 空きがない場合は0件を返し、所有キューを次の送信機会まで保持する。
func EncodeCombatEventsLimit(tick uint32, events []CombatEvent, limit int) ([]byte, int, error) {
	if len(events) == 0 {
		return nil, 0, ErrPacket
	}
	if limit < EventBatchHeaderSize {
		return nil, 0, nil
	}
	if limit > MaxEventDatagram-HeaderSize {
		return nil, 0, ErrPacket
	}
	data := make([]byte, EventBatchHeaderSize, MaxEventDatagram-HeaderSize)
	data[0] = EventBatchFormatVersion
	binary.BigEndian.PutUint32(data[2:], tick)
	count := 0
	for _, event := range events {
		if !validCombatEvent(event) {
			return nil, 0, ErrPacket
		}
		if len(data)+EventEntryHeaderSize+len(event.Payload) > limit {
			break
		}
		data = append(data, byte(event.Type))
		data = binary.BigEndian.AppendUint16(data, uint16(len(event.Payload)))
		data = append(data, event.Payload...)
		count++
	}
	if count == 0 {
		return nil, 0, nil
	}
	data[1] = byte(count)
	return data, count, nil
}

// validCombatEvent は戦闘イベントの本文が種類ごとの形式に合っているかを返す。
func validCombatEvent(event CombatEvent) bool {
	switch event.Type {
	case QuantizedShotTrace:
		_, err := DecodeQuantizedTrace(event.Payload)
		return err == nil
	case DamageApplied:
		if len(event.Payload) != 26 {
			return false // ダメージ通知の本文は固定26Bでなければならない。
		}
		if binary.BigEndian.Uint32(event.Payload[4:]) == 0 {
			return false // 攻撃者のIDが 0（無効）。
		}
		if binary.BigEndian.Uint32(event.Payload[8:]) == 0 {
			return false // 被弾者のIDが 0（無効）。
		}
		if binary.BigEndian.Uint16(event.Payload[24:]) == 0 {
			return false // ダメージ量 0 の通知は意味がない。
		}
		for offset := 12; offset < 24; offset += 4 {
			if !finite(readFloat(event.Payload[offset:])) {
				return false // 座標に NaN・無限大が含まれている。
			}
		}
		return true
	}
	return false // 戦闘イベントとして扱わない種類。
}

// 全体を検証してから返し、途中だけを適用しない。Reliableとは独立した非信頼の束。
func DecodeCombatEvents(data []byte) (uint32, []CombatEvent, error) {
	if len(data) < EventBatchHeaderSize {
		return 0, nil, ErrPacket
	}
	if len(data)+HeaderSize > MaxEventDatagram {
		return 0, nil, ErrPacket
	}
	if data[0] != EventBatchFormatVersion {
		return 0, nil, ErrPacket
	}
	if data[1] == 0 {
		return 0, nil, ErrPacket
	}
	events := make([]CombatEvent, 0, int(data[1]))
	offset := EventBatchHeaderSize
	for i := 0; i < int(data[1]); i++ {
		if len(data)-offset < EventEntryHeaderSize {
			return 0, nil, ErrPacket
		}
		kind := PacketType(data[offset])
		size := int(binary.BigEndian.Uint16(data[offset+1:]))
		offset += EventEntryHeaderSize
		if len(data)-offset < size {
			return 0, nil, ErrPacket
		}
		event := CombatEvent{Type: kind, Payload: append([]byte(nil), data[offset:offset+size]...)}
		if !validCombatEvent(event) {
			return 0, nil, ErrPacket
		}
		events = append(events, event)
		offset += size
	}
	if offset != len(data) {
		return 0, nil, ErrPacket
	}
	return binary.BigEndian.Uint32(data[2:]), events, nil
}
