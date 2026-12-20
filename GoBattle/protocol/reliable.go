// 信頼配送の送信待ち、再送と受信確認を担当するファイル。

package protocol

import (
	"encoding/binary"
	"errors"
)

// MaxReliableBacklog は ACK 待ちで保持できる信頼配送の件数上限。超えると接続を失敗扱いにする。
const MaxReliableBacklog = 32

// ErrReliable は信頼配送の束の形式が不正なときに返す。
var ErrReliable = errors.New("invalid reliable bundle")

// ErrBacklog は ACK 待ちが MaxReliableBacklog を超えたときに返す。
var ErrBacklog = errors.New("reliable backlog overflow")

// ReliableEntry は信頼配送する一件の通知。
type ReliableEntry struct {
	Sequence uint16     // 信頼配送の連番。
	Type     PacketType // 中身のパケット種別。
	Payload  []byte     // 中身の本文。
}

// ACK は連続して受理した最後の番号。欠番より先を適用しない。
// 接続ごとに一つ持ち、固定更新の所有者だけが操作する。
type ReliableChannel struct {
	nextSend     uint16          // 次に送信する連番。
	hasSent      bool            // 一度でも送信したか（nextSend の初期化判定）。
	lastReceived uint16          // 連続して受理した最後の受信連番。
	hasReceived  bool            // 一度でも受信したか（lastReceived が有効か）。
	backlog      []ReliableEntry // ACK 待ちの送信済み通知（再送対象）。
	failed       bool            // backlog 溢れなどで配送不能になったら true。
}

// PendingCount は ACK 待ちの件数。試合結果をロビーへ返す前の配送待ちに使う。
func (channel *ReliableChannel) PendingCount() int { return len(channel.backlog) }

// EncodeReliable は先頭から収まる分だけ束ねる。束に入らない後続は呼出元の再送キューに残る。
func EncodeReliable(entries []ReliableEntry) ([]byte, error) {
	return encodeReliableLimit(entries, MaxPayload)
}

// encodeReliableLimit は ACK 待ちの通知を先頭から limit byte に収まる分だけ束ねる。
func encodeReliableLimit(entries []ReliableEntry, limit int) ([]byte, error) {
	if limit < 6 || limit > MaxPayload {
		return nil, ErrReliable
	}
	if len(entries) == 0 {
		return nil, ErrReliable
	}
	data := []byte{0}
	for _, entry := range entries {
		if !validType(entry.Type) {
			return nil, ErrReliable
		}
		// Reliable の入れ子は仕様にない。再帰的な配送や解釈の曖昧さを作らない。
		if entry.Type == Reliable {
			return nil, ErrReliable
		}
		if len(entry.Payload) > 65535 {
			return nil, ErrReliable
		}
		// 通知を途中で分割しない。収まらない通知から先は次の束・再送へ回す。
		if len(data)+5+len(entry.Payload) > limit {
			break
		}
		start := len(data)
		data = append(data, make([]byte, 5+len(entry.Payload))...)
		binary.BigEndian.PutUint16(data[start:], entry.Sequence)
		data[start+2] = byte(entry.Type)
		binary.BigEndian.PutUint16(data[start+3:], uint16(len(entry.Payload)))
		copy(data[start+5:], entry.Payload)
		data[0]++
		if data[0] == 255 {
			break
		}
	}
	// 最初の一件さえ入らない場合は失敗。空の束を成功として送るとキューが進まない。
	if data[0] == 0 {
		return nil, ErrReliable
	}
	return data, nil
}

// DecodeReliable は束全体を検査してから返す。途中までの正常部分だけをゲームへ適用させない。
func DecodeReliable(data []byte) ([]ReliableEntry, error) {
	if len(data) == 0 {
		return nil, ErrReliable
	}
	if len(data) > MaxPayload {
		return nil, ErrReliable
	}
	if data[0] == 0 {
		return nil, ErrReliable
	}
	entries := make([]ReliableEntry, 0, int(data[0]))
	offset := 1
	for index := 0; index < int(data[0]); index++ {
		// 各通知の番号・種類・長さを読む前に、その固定ヘッダが残っているか確認する。
		if len(data)-offset < 5 {
			return nil, ErrReliable
		}
		entry := ReliableEntry{Sequence: binary.BigEndian.Uint16(data[offset:]), Type: PacketType(data[offset+2])}
		size := int(binary.BigEndian.Uint16(data[offset+3:]))
		offset += 5
		if !validType(entry.Type) {
			return nil, ErrReliable
		}
		if entry.Type == Reliable {
			return nil, ErrReliable
		}
		// 本文の途中切れを検出する。この束の前半も含めて適用せず再送を待つ。
		if len(data)-offset < size {
			return nil, ErrReliable
		}
		entry.Payload = append([]byte(nil), data[offset:offset+size]...)
		offset += size
		entries = append(entries, entry)
	}
	// 宣言件数を読み終えても余る byte は別メッセージ扱いにせず、束全体を拒否する。
	if offset != len(data) {
		return nil, ErrReliable
	}
	return entries, nil
}

// Queue は通知をコピーして番号を割り当てる。呼出元が元の byte 列を再利用しても再送内容を保つ。
func (channel *ReliableChannel) Queue(kind PacketType, payload []byte) error {
	_, err := channel.QueueWithSequence(kind, payload)
	return err
}

// QueueWithSequence は定義ページの受領待ちに使う番号も返す。Snapshot ACKではない。
func (channel *ReliableChannel) QueueWithSequence(kind PacketType, payload []byte) (uint16, error) {
	// 配送不能になった接続へ追加し続けない。呼出元はその接続だけを切断対象にする。
	if channel.failed {
		return 0, ErrBacklog
	}
	// 一つでも入らない通知を履歴に入れると、後続の再送も止まる。
	if _, err := EncodeReliable([]ReliableEntry{{Type: kind, Payload: payload}}); err != nil {
		return 0, err
	}
	if !channel.hasSent {
		channel.nextSend = 1
		channel.hasSent = true
	}
	entry := ReliableEntry{channel.nextSend, kind, append([]byte(nil), payload...)}
	channel.nextSend++
	channel.backlog = append(channel.backlog, entry)
	// 未受領の重要通知を黙って捨てず、失敗状態にしてゲーム側へ切断判断を返す。
	if len(channel.backlog) > MaxReliableBacklog {
		channel.failed = true
		return 0, ErrBacklog
	}
	return entry.Sequence, nil
}

// HasPending は指定番号の通知がまだ ACK 待ちかを返す。
func (channel *ReliableChannel) HasPending(sequence uint16) bool {
	for _, entry := range channel.backlog {
		if entry.Sequence == sequence {
			return true
		}
	}
	return false // その番号は ACK 済み（または未送信）。
}

// Pending は ACK 待ち件数を返す。送信回数や受信番号とは別の値。
func (channel *ReliableChannel) Pending() int { return len(channel.backlog) }

// Ack は欠番なく受理した末尾。個々の到着番号ではなく累積確認番号を相手へ返す。
func (channel *ReliableChannel) Ack() uint16 { return channel.lastReceived }

// Bundle は再送待ちの本文を作るだけでキューを削除しない。削除は OnAck の責務。
func (channel *ReliableChannel) Bundle() ([]byte, error) {
	return channel.BundleLimit(MaxPayload)
}

// BundleLimit は ACK 待ちの通知を limit byte 以内で束ねる。送るものがなければ nil, nil。
func (channel *ReliableChannel) BundleLimit(limit int) ([]byte, error) {
	if channel.failed {
		return nil, ErrBacklog
	}
	// nil,nil は送信不要。空束の不正パケットを生成しない。
	if len(channel.backlog) == 0 {
		return nil, nil
	}
	// 送信しても捨てない。100 ms の再送時にも同じ番号・本文を使う。
	return encodeReliableLimit(channel.backlog, limit)
}

// OnAck は累積 ACK までの通知を外す。uint16 の差を int16 で比較し、番号の折返しを扱う。
// 未確認キューは 32 件で、番号空間の半周を越える長さを保持しない前提。
func (channel *ReliableChannel) OnAck(ack uint16) {
	// キューに存在しない未来・過去番号で履歴を破棄しない。RTT履歴とも同じ範囲を消費する。
	found := false
	for _, entry := range channel.backlog {
		if entry.Sequence == ack {
			found = true
			break
		}
	}
	if !found {
		return
	}
	count := 0
	for _, entry := range channel.backlog {
		if entry.Sequence != ack {
			if int16(ack-entry.Sequence) <= 0 {
				break
			}
		}
		count++
	}
	channel.backlog = channel.backlog[count:]
}

// Receive は期待する次番号だけを適用候補にする。重複や欠番の先を捨て、再送で順序をそろえる。
func (channel *ReliableChannel) Receive(payload []byte) ([]ReliableEntry, error) {
	entries, err := DecodeReliable(payload)
	if err != nil {
		return nil, err
	}
	accepted := make([]ReliableEntry, 0, len(entries))
	for _, entry := range entries {
		expected := uint16(1)
		if channel.hasReceived {
			expected = channel.lastReceived + 1
		}
		// ACK を欠番より先へ進めない。重複の二重適用もここで防ぐ。
		if entry.Sequence != expected {
			continue
		}
		accepted = append(accepted, entry)
		channel.lastReceived = entry.Sequence
		channel.hasReceived = true
	}
	return accepted, nil
}
