// 入力コマンドの復号と時間単位の変換を担当するファイル。

package protocol

import (
	"encoding/binary"
	"errors"
	"math"
)

// ErrInput は入力コマンドが不正、または送信元と ClientID が一致しないときに返す。
var ErrInput = errors.New("invalid or unauthenticated player command")

// Command は PlayerCommand で届く1Tick分のプレイヤー入力。
type Command struct {
	ClientID       uint32     // 送信元のクライアントID。
	Sequence       uint32     // クライアントが付けた入力の連番。適用済み確認（LastProcessedSequence）に使う。
	Tick           uint32     // この入力を適用するサーバーTick。
	Move           [3]float32 // 移動入力ベクトル。
	Yaw            float32    // 視点の水平角（度）。
	Pitch          float32    // 視点の垂直角（度）。
	Buttons        byte       // 押下中ボタンのビット集合（Button* 定数）。
	ViewDelayTicks float32    // クライアントが見ていた表示の遅れ（Tick 単位、1/256 精度）。ラグ補償の巻き戻し量に使う。
	InputEpoch     byte       // クライアントが認識している試合の世代。サーバーの epoch と異なる入力は捨てる。
}

// Command.Buttons のビット割り当て。C++ 側の名前付き定数と同じ値で、通信形式は変えない。
const (
	ButtonJump   byte = 1
	ButtonFire   byte = 2
	ButtonReload byte = 4
	ButtonAim    byte = 8
	ButtonCrouch byte = 16
	ButtonSprint byte = 32
	ButtonHeld        = ButtonAim | ButtonCrouch | ButtonSprint
	// ButtonEdges は短い押下を落とさずまとめる対象。ADS は最新値だけを使うので含めない。
	ButtonEdges = ButtonJump | ButtonFire | ButtonReload
	ButtonAll   = ButtonEdges | ButtonHeld
)

// TicksPerSecond は固定更新と Tick 単位の時間換算の基準。
const TicksPerSecond = 60

// MillisecondsToTicks は ms を小数 Tick に直す。整数へ丸めると履歴参照時刻が変わるため丸めない。
func MillisecondsToTicks(milliseconds float32) float32 {
	return milliseconds * TicksPerSecond / 1000
}

// TicksToMilliseconds は Tick 数を切り捨てのミリ秒に直す。
func TicksToMilliseconds(ticks uint64) uint64 {
	return ticks * 1000 / TicksPerSecond
}

// finite は物理計算へ NaN・無限大を流さないための共通検査。
func finite(value float32) bool {
	if math.IsNaN(float64(value)) {
		return false // NaN は比較・計算を壊す。
	}
	return !math.IsInf(float64(value), 0)
}

// readFloat は 4 byte の IEEE 754 ビット列を復元する。呼出元が先に本文長を確認する。
func readFloat(data []byte) float32 {
	return math.Float32frombits(binary.BigEndian.Uint32(data))
}

// sessionClientID は接続へ割当て済みの ID。パケットの ID を権限の根拠にしない。
// 接続単位の sequence・epoch は server.message、発射 Tick の参照は server.fire が扱う。
func DecodeCommands(data []byte, sessionClientID uint32) ([]Command, error) {
	if sessionClientID < 2 {
		return nil, ErrInput
	}
	if len(data) == 0 {
		return nil, ErrInput
	}
	count := int(data[0])
	if count < 1 {
		return nil, ErrInput
	}
	// 一度に運べる冗長入力は 8 個まで。過大な件数で割当て・処理時間を増やさない。
	if count > 8 {
		return nil, ErrInput
	}
	// 件数と固定長 36 byte が一致しなければ全体を拒否し、前半だけを採用しない。
	if len(data) != 1+36*count {
		return nil, ErrInput
	}
	commands := make([]Command, 0, count)
	var previous uint32
	for offset := 1; offset < len(data); offset += 36 {
		entry := data[offset : offset+36]
		// ViewDelayTicks は uint16 の 1/256 Tick 固定小数。ms でも整数 Tick でもない。
		command := Command{
			ClientID: binary.BigEndian.Uint32(entry[0:4]),
			Sequence: binary.BigEndian.Uint32(entry[4:8]),
			Tick:     binary.BigEndian.Uint32(entry[8:12]),
			Move:     [3]float32{readFloat(entry[12:16]), readFloat(entry[16:20]), readFloat(entry[20:24])},
			Yaw:      readFloat(entry[24:28]), Pitch: readFloat(entry[28:32]),
			Buttons: entry[32], ViewDelayTicks: float32(binary.BigEndian.Uint16(entry[33:35])) / 256,
			InputEpoch: entry[35],
		}
		// 接続元に割り当てた ID と違う入力は、別プレイヤー操作として通さない。
		if command.ClientID != sessionClientID {
			return nil, ErrInput
		}
		for _, value := range []float32{command.Move[0], command.Move[1], command.Move[2], command.Yaw, command.Pitch} {
			if !finite(value) {
				return nil, ErrInput
			}
		}
		if command.Pitch < -89 {
			return nil, ErrInput
		}
		if command.Pitch > 89 {
			return nil, ErrInput
		}
		// ジャンプ・射撃・リロード・ADS 以外の未定義ビットをゲーム側へ渡さない。
		if command.Buttons & ^ButtonAll != 0 {
			return nil, ErrInput
		}
		if previous != 0 {
			// 束内は古い順に並ぶ仕様。同じ番号や逆順を混ぜた入力束を受け付けない。
			if command.Sequence <= previous {
				return nil, ErrInput
			}
		}
		previous = command.Sequence
		// C++ と同じ float32 加算後に角度を正規化する。
		yaw := float32(math.Mod(float64(command.Yaw+180), 360))
		if yaw < 0 {
			yaw += 360
		}
		command.Yaw = yaw - 180
		commands = append(commands, command)
	}
	return commands, nil
}
