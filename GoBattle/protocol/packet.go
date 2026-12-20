// パケット共通ヘッダーの符号化と復号を担当するファイル。

// Package protocol は既存 C++ 通信形式の境界。ゲーム状態や移動計算は所有しない。
package protocol

import (
	"encoding/binary"
	"errors"
)

// MaxPayload は一つの UDP パケット本文の最大長（byte）。
const MaxPayload = 1200

// HeaderSize はパケット共通ヘッダー長（種別1B＋本文長2B＋ACK2B）。
const HeaderSize = 5

// PacketType はパケット先頭1byteの種別番号。
type PacketType byte

const (
	Handshake               PacketType = 1  // 接続要求（Join）。
	HandshakeAck            PacketType = 2  // 接続受理（JoinAck）。
	Reject                  PacketType = 3  // 接続拒否。
	PlayerCommand           PacketType = 10 // プレイヤー入力（Command）。
	TransformSnapshot       PacketType = 11 // 旧形式の位置スナップショット。
	WorldSnapshot           PacketType = 12 // 旧形式の全体スナップショット。
	ProjectileSpawn         PacketType = 13 // 弾の発射通知。
	ProjectileImpact        PacketType = 14 // 弾の着弾通知。
	DamageApplied           PacketType = 15 // ダメージ適用通知。
	PlayerKilled            PacketType = 16 // プレイヤー撃破通知。
	ShotTrace               PacketType = 19 // 射撃の弾道（Trace）。
	Ping                    PacketType = 20 // 往復時間計測の要求。
	Pong                    PacketType = 21 // 往復時間計測の応答。
	CombatEvents            PacketType = 23 // 複数の戦闘イベントを束ねたもの。
	QuantizedSnapshot       PacketType = 24 // 量子化スナップショット。
	EntityDefinitions       PacketType = 25 // 可視スロット定義（スロットとプレイヤーの対応付け）。
	PlayerMetadata          PacketType = 26 // スコア・戦闘状態などのプレイヤーメタデータ。
	PlayerIdentity          PacketType = 27 // プレイヤー表示名の対応表。
	QuantizedShotTrace      PacketType = 28 // 量子化された弾道。
	SnapshotBaselineRequest PacketType = 29 // 差分の基準を失ったクライアントからの完全スナップショット要求。
	Reliable                PacketType = 30 // 信頼配送の束（ReliableEntry の列）。
	Disconnect              PacketType = 31 // 切断通知。
	RuntimeSettings         PacketType = 32 // ネットワーク設定（NetworkSettings）。
	ReliableAck             PacketType = 33 // 信頼配送の受信確認。
	SnapshotEvents          PacketType = 34 // スナップショットとイベントをまとめた本文。
	MatchModeStatus         PacketType = 35 // 対戦形式、チーム得点、安全地帯の状態。
	Chat                    PacketType = 40 // チャット。
)

// ErrPacket はパケットの種別・長さが不正なときに返す。
var ErrPacket = errors.New("invalid battle packet")

// Packet は共通ヘッダーを解釈した1パケット。
type Packet struct {
	Type    PacketType // パケット種別。
	Ack     uint16     // 相手から連続して受理した最後の信頼配送番号。
	Payload []byte     // 本文（受信バッファからコピー済み）。
}

// validType は通信仕様に存在する番号かだけを判定する。送信方向ごとの許可は server.message が決める。
func validType(value PacketType) bool {
	switch value {
	// 既存形式との互換番号を受理する。ここで true でもクライアントからその操作を許可するとは限らない。
	case Handshake, HandshakeAck, Reject, PlayerCommand, TransformSnapshot, WorldSnapshot,
		ProjectileSpawn, ProjectileImpact, DamageApplied, PlayerKilled, ShotTrace, Ping, Pong,
		Reliable, Disconnect, RuntimeSettings, ReliableAck, Chat, CombatEvents, QuantizedSnapshot, EntityDefinitions, PlayerMetadata, PlayerIdentity, QuantizedShotTrace, SnapshotBaselineRequest, SnapshotEvents, MatchModeStatus:
		return true
	}
	// 未定義の番号をゲーム処理へ渡さない。
	return false
}

// DecodePacket は 5 byte のヘッダと本文長を検査する。整数は C++ と同じネットワーク順（big endian）。
func DecodePacket(data []byte) (Packet, error) {
	// ヘッダを読む前の境界確認。短い UDP でスライス範囲外へアクセスしない。
	if len(data) < HeaderSize {
		return Packet{}, ErrPacket
	}
	packetType := PacketType(data[0])
	if !validType(packetType) {
		return Packet{}, ErrPacket
	}
	// ヘッダー内の本文長をネットワーク順で読み取る。
	size := int(binary.BigEndian.Uint16(data[1:3]))
	// 相手が宣言した長さを信用して大きな本文を扱わない。
	if size > MaxPayload {
		return Packet{}, ErrPacket
	}
	// 途中切れだけでなく余剰データも拒否し、一つの UDP の解釈を一意にする。
	if len(data) != HeaderSize+size {
		return Packet{}, ErrPacket
	}
	// 呼出元の受信バッファ再利用で内容が書き換わらないようコピーする。
	return Packet{packetType, binary.BigEndian.Uint16(data[3:5]), append([]byte(nil), data[5:]...)}, nil
}

// EncodePacket は構造体のメモリを送らず、型・本文長・ACK を決まった幅で書く。
func EncodePacket(packet Packet) ([]byte, error) {
	if !validType(packet.Type) {
		return nil, ErrPacket
	}
	// UDP 本文の仕様上限を越えた状態を、長さ欄だけ切り詰めて送らない。
	if len(packet.Payload) > MaxPayload {
		return nil, ErrPacket
	}
	data := make([]byte, HeaderSize+len(packet.Payload))
	data[0] = byte(packet.Type)
	binary.BigEndian.PutUint16(data[1:3], uint16(len(packet.Payload)))
	binary.BigEndian.PutUint16(data[3:5], packet.Ack)
	copy(data[5:], packet.Payload)
	return data, nil
}
