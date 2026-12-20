// 座標や角度の量子化と可変長整数の処理を担当するファイル。

package protocol

import (
	"encoding/binary"
	"errors"
	"math"
)

// QuantizedProtocolVersion は量子化形式が対応するプロトコルバージョン。
const QuantizedProtocolVersion = ProtocolVersion

// QuantizedFormatVersion は量子化スナップショット本文の形式番号。
const QuantizedFormatVersion = 1
const QuantizedTraceMaxCentimeters = 30003 // 300.01m許容+両端cm丸めの最大差sqrt(3)*.01mを包含。

// ErrQuantized は量子化データの符号化/復号に失敗したときに返す。
var ErrQuantized = errors.New("invalid quantized state")

// Quantize は有限値を step 単位で四捨五入し、表現可能な整数範囲に収める。
// 不正な値や刻みはエラーとし、範囲外の有限値は端に丸める。
func Quantize(value float64, step float64, minimum, maximum int32) (int32, error) {
	if math.IsNaN(value) || math.IsInf(value, 0) {
		return 0, ErrQuantized
	}
	if math.IsNaN(step) || math.IsInf(step, 0) || step <= 0 || minimum > maximum {
		return 0, ErrQuantized
	}
	rounded := math.Round(value / step)
	if rounded < float64(minimum) {
		rounded = float64(minimum)
	}
	if rounded > float64(maximum) {
		rounded = float64(maximum)
	}
	return int32(rounded), nil
}

// Dequantize は量子化した整数を step 倍して元の単位の値に戻す。
func Dequantize(value int32, step float64) float64 { return float64(value) * step }

// Zigzag は符号付きの小さい整数を小さい非負整数に変換し、可変長符号化のサイズを抑える。
func Zigzag(value int32) uint32 { return uint32(value<<1) ^ uint32(value>>31) }

// Unzigzag は Zigzag の逆変換。
func Unzigzag(value uint32) int32 { return int32(value>>1) ^ -int32(value&1) }

// AppendVarint は非負整数を可変長（Uvarint）で追記する。
func AppendVarint(data []byte, value uint32) []byte { return binary.AppendUvarint(data, uint64(value)) }

// AppendSigned は符号付き整数を Zigzag してから可変長で追記する。
func AppendSigned(data []byte, value int32) []byte { return AppendVarint(data, Zigzag(value)) }

// quantReader は量子化本文を先頭から読む。途中で失敗したらエラーを保持し以降は空値を返す。
type quantReader struct {
	data   []byte // 読み取り対象の本文。
	offset int    // 次に読む位置（byte）。
	err    error  // 最初に起きた読み取りエラー。
}

// bytes は不足時にエラーを保持し、後続の固定幅読み取りが範囲外アクセスしない長さを返す。
// 呼び出し元は done で全体の失敗を確認する。
func (reader *quantReader) bytes(size int) []byte {
	if reader.err != nil {
		return make([]byte, size)
	}
	if len(reader.data)-reader.offset < size {
		reader.err = ErrQuantized
		return make([]byte, size)
	}
	data := reader.data[reader.offset : reader.offset+size]
	reader.offset += size
	return data
}

// varint は可変長整数を1つ読む。壊れた・冗長な表現は reader.err に記録する。
func (reader *quantReader) varint() uint32 {
	if reader.err != nil {
		return 0
	}
	value, count := binary.Uvarint(reader.data[reader.offset:])
	if count <= 0 || value > math.MaxUint32 {
		reader.err = ErrQuantized
		return 0
	}
	// 非正規の長い表現も拒否し、同じ整数を一意に符号化する。
	if count != len(binary.AppendUvarint(nil, value)) {
		reader.err = ErrQuantized
		return 0
	}
	reader.offset += count
	return uint32(value)
}

// signed は Zigzag 符号化された符号付き整数を1つ読む。
func (reader *quantReader) signed() int32 { return Unzigzag(reader.varint()) }

// done はエラーなく本文を最後まで読み切ったかを返す。
func (reader *quantReader) done() bool { return reader.err == nil && reader.offset == len(reader.data) }

// QuantizePosition は位置の各軸を step 単位の整数にする。
func QuantizePosition(position [3]float32, step float64) ([3]int32, error) {
	var result [3]int32
	for axis, value := range position {
		q, err := Quantize(float64(value), step, math.MinInt32, math.MaxInt32)
		if err != nil {
			return result, err
		}
		result[axis] = q
	}
	return result, nil
}

// QuantizeAngles はyawを360度周期に正規化し、pitchを上下90度に収めて各ビット幅に変換する。
func QuantizeAngles(yaw, pitch float32) (uint16, uint16, error) {
	if !finite(yaw) || !finite(pitch) {
		return 0, 0, ErrQuantized
	}
	angle := math.Mod(float64(yaw), 360)
	if angle < 0 {
		angle += 360
	}
	y := uint16(math.Round(angle/(360/float64(uint32(1)<<YawBits)))) % uint16(1<<YawBits)
	p := math.Max(-90, math.Min(90, float64(pitch)))
	q := uint16(math.Round((p + 90) / 180 * float64((1<<PitchBits)-1)))
	return y, q, nil
}

// QuantizeVertical は垂直速度を VerticalMin〜VerticalMax に収めて VerticalBits 幅の整数にする。
func QuantizeVertical(value float32) (uint16, error) {
	if !finite(value) {
		return 0, ErrQuantized
	}
	clamped := math.Max(VerticalMin, math.Min(VerticalMax, float64(value)))
	return uint16(math.Round((clamped - VerticalMin) / (VerticalMax - VerticalMin) * float64((1<<VerticalBits)-1))), nil
}

// DequantizeVertical は QuantizeVertical の逆変換。
func DequantizeVertical(value uint16) float64 {
	return float64(value)*(VerticalMax-VerticalMin)/float64((1<<VerticalBits)-1) + VerticalMin
}

// Sequence16After は16ビット番号の巻き戻りを考慮する。比較対象の間隔は半周未満である必要がある。
func Sequence16After(a, b uint16) bool { return int16(a-b) > 0 }

// MovementMode は排他的な姿勢を1バイトに収め、差分履歴の容量を維持する。
type MovementMode byte

const (
	Standing MovementMode = iota
	Crouching
	Sprinting
)

// PublicState は他プレイヤー向けの量子化状態。自分専用のHPや入力確認番号は含まない。
type PublicState struct {
	Position              [3]int32 // 量子化した位置（PositionStepPublic 単位）。
	Yaw, Pitch            uint16   // 量子化した水平角・垂直角。
	Movement              MovementMode
	Alive, ADS, Reloading bool // 生存中か、照準中（ADS）か、リロード中か。
}

// 下位2ビットは移動種別、上位は屈伸の途中の段階。端点は種別だけで表せる。
func (mode MovementMode) kind() MovementMode { return mode & 3 }
func (mode MovementMode) transition() byte   { return byte(mode >> 2) }
func (mode MovementMode) withTransition(step byte) MovementMode {
	return mode.kind() | MovementMode(step<<2)
}

// QuantizePublic はプレイヤー状態から他プレイヤーへ送る公開状態を作る。
func QuantizePublic(player PlayerState) (PublicState, error) {
	position, err := QuantizePosition(player.Position, PositionStepPublic)
	if err != nil {
		return PublicState{}, err
	}
	yaw, pitch, err := QuantizeAngles(player.Yaw, player.Pitch)
	if err != nil {
		return PublicState{}, err
	}
	mode := Standing
	if player.Crouching {
		mode = Crouching
	} else if player.Sprinting {
		mode = Sprinting
	}
	if player.CrouchStep > CrouchTicks {
		return PublicState{}, ErrQuantized
	}
	step := player.CrouchStep
	if step == CrouchTicks {
		step = 0
	}
	return PublicState{Position: position, Yaw: yaw, Pitch: pitch, Alive: player.LifeState == 0, ADS: player.Aiming, Reloading: player.Reloading, Movement: mode.withTransition(step)}, nil
}

// OwnState は本人の予測補正に使う位置・速度・入力確認と、HP・弾数を保持する。
type OwnState struct {
	Slot       byte     // 本人のスロット番号。
	Generation uint32   // スロットの世代。
	Position   [3]int32 // 量子化した位置（PositionStepOwn 単位、公開状態より高精度）。
	Vertical   uint16   // 量子化した垂直速度。
	Grounded   bool     // 接地しているか。
	Sequence   uint16   // 最後に適用した入力連番の下位16bit。
	HP, Ammo   uint16   // HP と残弾数。
}

// QuantizeOwn はプレイヤー状態から本人へ送る状態（HP・残弾・入力確認を含む）を作る。
func QuantizeOwn(player PlayerState, slot byte, generation uint32) (OwnState, error) {
	if slot >= MaxWireSlots || generation == 0 || player.HP > MaxHP || player.Ammo > MaxAmmo {
		return OwnState{}, ErrQuantized
	}
	position, err := QuantizePosition(player.Position, PositionStepOwn)
	if err != nil {
		return OwnState{}, err
	}
	vertical, err := QuantizeVertical(player.VerticalVelocity)
	if err != nil {
		return OwnState{}, err
	}
	return OwnState{slot, generation, position, vertical, player.Grounded, uint16(player.LastProcessedSequence), player.HP, player.Ammo}, nil
}
