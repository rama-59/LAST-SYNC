// AOI の起動設定と、候補選択で使う距離・角度の閾値を定義する。

package server

import (
	"fmt"
	"math"

	"hkframework/battle/protocol"
)

// InterestOptions は観測者ごとの AOI の半径（m）、扇形の開き角（度）、保持時間と人数枠。
type InterestOptions struct {
	NearEnter        float64 `json:"nearEnter"`
	NearExit         float64 `json:"nearExit"`
	FarEnter         float64 `json:"farEnter"`
	FarExit          float64 `json:"farExit"`
	ConeEnterDegrees float64 `json:"coneEnterDeg"`
	ConeExitDegrees  float64 `json:"coneExitDeg"`
	LingerTicks      int64   `json:"lingerTicks"`
	MaxOthers        int     `json:"maxOthers"`
}

// DefaultInterestOptions は近距離の全方位表示を維持し、前方の遠距離と短い振り向きをカバーする。
func DefaultInterestOptions() InterestOptions {
	return InterestOptions{
		NearEnter: protocol.AOIEnterRadius, NearExit: protocol.AOIExitRadius,
		FarEnter: -1, FarExit: -1, ConeEnterDegrees: 120, ConeExitDegrees: 150,
		LingerTicks: 2 * protocol.TicksPerSecond, MaxOthers: protocol.AOIMaxOthers,
	}
}

// interestBounds は入場または退出に使う半径の二乗と、扇形の半角の余弦。
type interestBounds struct {
	nearSquared, farSquared, minCosine float64
}

// interestLimits はサーバーの起動時に一度計算し、全観測者で共有する選択条件。
type interestLimits struct {
	enter, exit, gridExit interestBounds
	lingerTicks           uint32
	maxOthers             int
}

// limits は起動設定を内積で比較できる形に変換する。円形のみの設定では従来どおり範囲外で即退出する。
func (options InterestOptions) limits() interestLimits {
	if options.ConeEnterDegrees == 0 {
		options.FarEnter, options.FarExit = options.NearEnter, options.NearExit
	}
	if options.FarEnter == options.NearEnter && options.FarExit == options.NearExit {
		options.LingerTicks = 0
	}
	bounds := func(near, far, degrees float64) interestBounds {
		if far == -1 {
			far = math.Inf(1)
		}
		if degrees == 360 {
			near = far // 全方位なので、真上・真下も含めて距離だけで判定できる。
		}
		// 直角などの境界上で、三角関数の丸め誤差だけで対象を除外しない。
		return interestBounds{nearSquared: near * near, farSquared: far * far, minCosine: math.Cos(degrees*(math.Pi/360)) - 1e-15}
	}
	return interestLimits{
		enter:       bounds(options.NearEnter, options.FarEnter, options.ConeEnterDegrees),
		exit:        bounds(options.NearExit, options.FarExit, options.ConeExitDegrees),
		gridExit:    bounds(options.NearExit, options.FarExit, min(360, options.ConeExitDegrees+360.0/interestHeadingCount)),
		lingerTicks: uint32(options.LingerTicks),
		maxOthers:   options.MaxOthers,
	}
}

// Validate は起動引数・次回試合の両方で使う AOI 設定の制約を検証する。
func (options InterestOptions) Validate() error {
	unlimited := options.FarEnter == -1 && options.FarExit == -1
	radii := []float64{options.NearEnter, options.NearExit}
	if !unlimited {
		radii = append(radii, options.FarEnter, options.FarExit)
	}
	for _, radius := range radii {
		if radius < 0 || math.IsNaN(radius) || math.IsInf(radius, 0) {
			return fmt.Errorf("aoi near and far radii must be finite and nonnegative")
		}
	}
	if options.NearEnter > options.NearExit || options.FarEnter > options.FarExit {
		return fmt.Errorf("aoi-near-enter and aoi-far-enter must each be <= the corresponding exit radius")
	}
	if !unlimited && (options.FarEnter < options.NearEnter || options.FarExit < options.NearExit) {
		return fmt.Errorf("aoi-far-enter and aoi-far-exit must each be >= the corresponding near radius")
	}
	coneDisabled := options.ConeEnterDegrees == 0 && options.ConeExitDegrees == 0
	if !coneDisabled && !(0 < options.ConeEnterDegrees && options.ConeEnterDegrees <= options.ConeExitDegrees && options.ConeExitDegrees <= 360) {
		return fmt.Errorf("aoi-cone-enter-deg and aoi-cone-exit-deg must satisfy 0 < enter <= exit <= 360, or both be 0")
	}
	if options.LingerTicks < 0 || options.LingerTicks > math.MaxUint32 {
		return fmt.Errorf("aoi-linger-ticks must be 0..%d", int64(math.MaxUint32))
	}
	if options.MaxOthers < 1 || options.MaxOthers > protocol.AOIMaxOthers {
		return fmt.Errorf("aoi-max-others must be 1..%d", protocol.AOIMaxOthers)
	}
	return nil
}

// SetInterestOptions は起動引数を検証し、接続を受け付ける前に選択条件を確定する。
func (server *Server) SetInterestOptions(options InterestOptions) error {
	if server.connection != nil {
		return fmt.Errorf("select interest options before Run")
	}
	if err := options.Validate(); err != nil {
		return err
	}
	server.interest = options.limits()
	server.startupInterest, server.activeInterest = options, options
	server.hasStartupInterest = true
	return nil
}
