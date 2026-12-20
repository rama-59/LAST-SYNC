// 接続要求と応答、設定通知、ping の符号化と検証を担当するファイル。

package protocol

import (
	"encoding/binary"
	"errors"
	"math"
	"unicode/utf8"
)

// ErrConnection は Join・JoinAck・ネットワーク設定の符号化/復号で形式が不正なときに返す。
var ErrConnection = errors.New("invalid connection message")

// Join はクライアントが接続開始時に送る Handshake 本文。
type Join struct {
	Version uint16   // クライアントが話すプロトコルのバージョン。
	Name    string   // クライアントが希望する表示名（UTF-8、byte 数で制限）。
	UserID  [16]byte // ロビー管理時は不透明な入場チケット。ログに出さない。
	Guest   bool     // ゲスト（ロビー非管理）接続なら true。
	Nonce   uint64   // 接続試行ごとの乱数（0 は不正）。再送された Handshake を同じ試行として束ねるのに使う。
}

// validName は UTF-8 の byte 数と制御文字を制限し、表示名を通信・表示に使える範囲へ絞る。
func validName(name string, maximum int) bool {
	if len(name) == 0 {
		return false // 空の名前は表示できない。
	}
	if len(name) > maximum {
		return false // 上限 byte 数を超えている。
	}
	// 壊れた文字列を後段の表示名処理へ渡さない。maximum は文字数ではなく byte 数。
	if !utf8.ValidString(name) {
		return false // 壊れた UTF-8 は表示できない。
	}
	for _, code := range name {
		if code <= 31 {
			return false // C0 制御文字（改行など）は表示を崩す。
		}
		if code >= 127 {
			if code <= 159 {
				return false // DEL と C1 制御文字は表示を崩す。
			}
		}
	}
	return true
}

// DecodeJoin は名前長に応じた可変部分を検査してから ID と nonce を読む。入場許可は server.handshake が行う。
func DecodeJoin(data []byte) (Join, error) {
	// 少なくとも一文字の名前と固定欄が必要。長さ欄を読む前に下限を確認する。
	if len(data) < 29 {
		return Join{}, ErrConnection
	}
	nameSize := int(data[2])
	// 可変の名前を飛ばした位置に固定欄が正確にあることを保証し、ずれた ID を読まない。
	if len(data) != 28+nameSize {
		return Join{}, ErrConnection
	}
	join := Join{Version: binary.BigEndian.Uint16(data), Name: string(data[3 : 3+nameSize])}
	if !validName(join.Name, 48) {
		return Join{}, ErrConnection
	}
	offset := 3 + nameSize
	copy(join.UserID[:], data[offset:offset+16])
	// 未設定を表す全ゼロを参加者識別子として受け付けない。
	if join.UserID == [16]byte{} {
		return Join{}, ErrConnection
	}
	// bool として定義された 0/1 以外を、勝手に true と解釈しない。
	if data[offset+16] > 1 {
		return Join{}, ErrConnection
	}
	join.Guest = data[offset+16] == 1
	join.Nonce = binary.BigEndian.Uint64(data[offset+17:])
	// 同じ接続試行の候補アドレスを束ねるための値が未設定なら、接続を作らない。
	if join.Nonce == 0 {
		return Join{}, ErrConnection
	}
	return join, nil
}

// JoinAck はサーバーが接続を受け入れたときに返す HandshakeAck 本文。
type JoinAck struct {
	ClientID       uint32 // サーバーが割り当てたクライアントID（0 は無効、1 はサーバー予約）。
	ServerTick     uint32 // 応答時点のサーバーTick。クライアントの時刻合わせの起点になる。
	Name           string // サーバーが確定した表示名。
	MapFingerprint uint64 // サーバーが読み込んだマップの指紋。クライアント側のマップと一致するか確認する。
}

// EncodeJoinAck はサーバーが選んだ ClientID・表示名・Tick・マップ指紋を返す。
func EncodeJoinAck(ack JoinAck) ([]byte, error) {
	// 0 は無効、1 はサーバー予約。プレイヤーへ予約 ID を割り当てない。
	if ack.ClientID < 2 {
		return nil, ErrConnection
	}
	if !validName(ack.Name, 80) {
		return nil, ErrConnection
	}
	data := make([]byte, 17+len(ack.Name))
	binary.BigEndian.PutUint32(data, ack.ClientID)
	binary.BigEndian.PutUint32(data[4:], ack.ServerTick)
	data[8] = byte(len(ack.Name))
	copy(data[9:], ack.Name)
	binary.BigEndian.PutUint64(data[9+len(ack.Name):], ack.MapFingerprint)
	return data, nil
}

// NetworkSettings は RuntimeSettings で通知する、起動時に確定したネットワーク設定。
type NetworkSettings struct {
	Revision             uint32  // 設定の世代番号。0 は未受信扱いなので送らない。
	SnapshotInterval     uint32  // スナップショットを送る間隔（Tick 数）。
	InterpolationDelayMS uint32  // クライアントが他プレイヤーを補間表示する遅延（ms、最大 1000）。
	CorrectionSpeed      float32 // 予測位置をサーバー位置へ寄せる補正速度。
}

// 起動時に確定したネットワーク設定を既存 C++ と同じ 16 byte で通知する。
func EncodeSettings(settings NetworkSettings) ([]byte, error) {
	// クライアントが未受信扱いにする世代 0 は送らない。
	if settings.Revision == 0 {
		return nil, ErrConnection
	}
	if settings.SnapshotInterval == 0 {
		return nil, ErrConnection
	}
	if settings.InterpolationDelayMS > 1000 {
		return nil, ErrConnection
	}
	// NaN や無限速度を補間・補正へ伝播させない。
	if !finite(settings.CorrectionSpeed) {
		return nil, ErrConnection
	}
	if settings.CorrectionSpeed < 0 {
		return nil, ErrConnection
	}
	if settings.CorrectionSpeed > 10 {
		return nil, ErrConnection
	}
	data := make([]byte, 16)
	binary.BigEndian.PutUint32(data, settings.Revision)
	binary.BigEndian.PutUint32(data[4:], settings.SnapshotInterval)
	binary.BigEndian.PutUint32(data[8:], settings.InterpolationDelayMS)
	binary.BigEndian.PutUint32(data[12:], math.Float32bits(settings.CorrectionSpeed))
	return data, nil
}

// EncodePong は受け取った計測値を改変せず返し、別欄にサーバー Tick を付ける。
func EncodePong(timestamp, serverTick uint32) []byte {
	data := make([]byte, 8)
	binary.BigEndian.PutUint32(data, timestamp)
	binary.BigEndian.PutUint32(data[4:], serverTick)
	return data
}

// DecodePing は既存 C++ の 8 byte 形式を要求する。先頭の計測値だけを Pong へ折り返す。
func DecodePing(data []byte) (uint32, error) {
	if len(data) != 8 {
		return 0, ErrConnection
	}
	return binary.BigEndian.Uint32(data), nil
}
