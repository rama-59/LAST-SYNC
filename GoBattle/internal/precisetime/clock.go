// 単調な経過時間の計算を担当するファイル。

// Package precisetime は計測用の経過時間と壁時計時刻を同じ起点から提供する。
package precisetime

import (
	"math/bits"
	"time"
)

// Metadata は計測器の由来を示す。カウンター周期は測定処理の精度保証ではない。
type Metadata struct {
	Backend            string  `json:"backend"`                        // 時計の実装名（例: Windows の高精度カウンター）。
	CounterFrequencyHz int64   `json:"counter_frequency_hz,omitempty"` // 高精度カウンターの周波数（Hz）。カウンターを使わない場合は省略。
	CounterPeriodNS    float64 `json:"counter_period_ns,omitempty"`    // カウンター1刻みの長さ（ns）。
	ElapsedUnit        string  `json:"elapsed_unit"`                   // 経過時間の単位（例: ns）。
}

// Since は Now と同じ時計を使用する。短い処理のゼロ値を人工的に補正しない。
func Since(started time.Time) time.Duration {
	return Now().Sub(started)
}

// counterDuration は整数商と余りを分け、稼働時間による乗算の桁あふれを避ける。
// 戻り値の範囲は time.Duration と同じ。周波数は呼び出し側で正数を保証する。
func counterDuration(delta, frequency int64) time.Duration {
	seconds := delta / frequency
	remainder := delta % frequency
	isNegative := remainder < 0
	if isNegative {
		remainder = -remainder
	}
	high, low := bits.Mul64(uint64(remainder), uint64(time.Second))
	nanoseconds, _ := bits.Div64(high, low, uint64(frequency))
	fraction := time.Duration(nanoseconds)
	if isNegative {
		fraction = -fraction
	}
	return time.Duration(seconds)*time.Second + fraction
}
