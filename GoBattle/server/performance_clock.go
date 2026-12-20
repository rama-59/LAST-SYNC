// 性能計測に使う時刻と経過時間を担当するファイル。

package server

import (
	"time"

	"hkframework/battle/internal/precisetime"
)

// 計測の開始・終了は同じ時計へ統一し、Windows の短時間処理も QPC で記録する。
func metricNow() time.Time {
	return precisetime.Now()
}

// metricSince は計測用の高精度時計で started からの経過時間を返す。
func metricSince(started time.Time) time.Duration {
	return precisetime.Since(started)
}
