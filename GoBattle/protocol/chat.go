// サーバーから配信するチャットの形式と入力検証を担当するファイル。

package protocol

import (
	"encoding/binary"
	"strings"
	"unicode"
	"unicode/utf8"
)

// 既存 ChatSerializer と同じ長さ制約。送信者 ID だけを認可済みセッションへ置換する。
func AuthoritativeChat(data []byte, sender uint32) ([]byte, error) {
	if sender < 2 {
		return nil, ErrPacket
	}
	// 送信者 4 byte と本文長 2 byte が揃う前に長さ欄を読まない。
	if len(data) < 6 {
		return nil, ErrPacket
	}
	size := int(binary.BigEndian.Uint16(data[4:6]))
	if size > 512 {
		return nil, ErrPacket
	}
	// 宣言長と違う本文を配信しない。本文は最大 512 byte で、文字数ではない。
	if len(data) != 6+size {
		return nil, ErrPacket
	}
	// ロビーと同じ基準で表示不能な本文を拒否し、他の参加者の表示を壊さない。
	text := string(data[6:])
	if !utf8.ValidString(text) {
		return nil, ErrPacket
	}
	if strings.TrimSpace(text) == "" {
		return nil, ErrPacket
	}
	if strings.IndexFunc(text, unicode.IsControl) >= 0 {
		return nil, ErrPacket
	}
	// 元の受信データは変更せずコピーへ正式な送信者 ID を入れる。
	result := append([]byte(nil), data...)
	binary.BigEndian.PutUint32(result, sender)
	return result, nil
}
