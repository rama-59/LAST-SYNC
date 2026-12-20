// 過去状態を使う判定の遅延設定と診断出力を担当するファイル。

package server

import (
	"io"
	"math"
	"time"

	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
)

// 起動処理だけが呼ぶ。設定値や通信形式を変えず、診断の保存先を選ぶ。
func (server *Server) SetDiagnosticOutput(output io.Writer) {
	server.diagnostics.SetOutput(output)
}

// C++ ValidateViewDelay と同じ目安。RTT/2 の代わりに入力の経過 Tick を使う。
func (server *Server) validateViewDelay(peer *session, command protocol.Command) {
	declared := simulation.ClampRewind(command.ViewDelayTicks, server.settings.maximumRewindTicks())
	age := float32(0)
	// 未来 Tick の差を符号なし整数で引くと巨大な遅延になるため、経過は過去側だけ数える。
	if command.Tick < server.tick {
		age = float32(server.tick - command.Tick)
	}
	// 全て Tick 単位へそろえる。補間待ち時間と配信間隔の半分を表示遅延の目安に加える。
	estimated := age + protocol.MillisecondsToTicks(float32(server.settings.RemoteInterpolationDelayMS)) + float32(server.settings.SnapshotIntervalTicks)*0.5
	tolerance := protocol.MillisecondsToTicks(float32(server.settings.RewindWarningToleranceMS))
	// 差が許容範囲なら診断不要。この比較はレイや当たり判定の形状を変えない。
	if math.Abs(float64(declared-estimated)) <= float64(tolerance) {
		return
	}
	// 警告だけでは入力を拒否せず、命中範囲も広げない。ログ量は C++ と同じ制限。
	peer.rewindWarnings++
	if peer.rewindWarnings != 1 {
		// 継続する異常でログを埋めない。回数は数え続け、初回と 60 回ごとだけ記録する。
		if peer.rewindWarnings%60 != 0 {
			return
		}
	}
	server.metricEvent("rewind_warning", peer.id)
	var logStarted time.Time
	if server.metrics != nil {
		logStarted = metricNow()
	}
	server.diagnostics.Printf("rewind warning client=%d declared_ticks=%.3f estimated_ticks=%.3f tolerance_ms=%d count=%d",
		peer.id, declared, estimated, server.settings.RewindWarningToleranceMS, peer.rewindWarnings)
	if server.metrics != nil {
		if server.metrics.detail.inFixed {
			server.metrics.detail.current.DiagnosticWriteMS += milliseconds(metricSince(logStarted))
			server.metrics.detail.current.DiagnosticWrites++
		}
	}
}
