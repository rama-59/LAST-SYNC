// 単調な経過時間の計算を検証するテスト。

package precisetime

import (
	"math"
	"runtime"
	"testing"
	"time"
)

func TestCounterDuration(t *testing.T) {
	tests := []struct {
		name      string
		delta     int64
		frequency int64
		want      time.Duration
	}{
		{"zero", 0, 10_000_000, 0},
		{"single QPC count", 1, 10_000_000, 100 * time.Nanosecond},
		{"fraction", 12_345_678, 10_000_000, time.Second + 234_567_800*time.Nanosecond},
		{"negative", -12_345_678, 10_000_000, -time.Second - 234_567_800*time.Nanosecond},
		{"integer truncation", 1, 3, 333_333_333 * time.Nanosecond},
		{"long uptime", 30 * 24 * 60 * 60 * 10_000_000, 10_000_000, 30 * 24 * time.Hour},
		{"wide frequency remainder", math.MaxInt64 - 1, math.MaxInt64, time.Second - time.Nanosecond},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			got := counterDuration(test.delta, test.frequency)
			if got != test.want {
				t.Fatalf("counterDuration(%d, %d) = %s, want %s", test.delta, test.frequency, got, test.want)
			}
		})
	}
}

func TestShortElapsedAndClockMetadata(t *testing.T) {
	metadata := Info()
	if metadata.ElapsedUnit != "nanoseconds" {
		t.Fatalf("unexpected timer metadata: %+v", metadata)
	}
	if runtime.GOOS == "windows" {
		if metadata.Backend != "windows-query-performance-counter" {
			t.Fatalf("Windows did not select QPC: %+v", metadata)
		}
		if metadata.CounterFrequencyHz <= 0 {
			t.Fatalf("missing QPC frequency: %+v", metadata)
		}
	}

	// Sleep の粒度に依存せず、短い実処理を計測する。値の水増しは認めない。
	previous := Now()
	var sum uint64
	positiveSamples := 0
	for sample := 0; sample < 100; sample++ {
		started := Now()
		if started.Before(previous) {
			t.Fatal("clock moved backwards")
		}
		for index := uint64(1); index <= 1000; index++ {
			sum = (sum + index) ^ (sum >> 7)
		}
		finished := Now()
		elapsed := finished.Sub(started)
		if elapsed < 0 {
			t.Fatal("negative elapsed time")
		}
		if elapsed > 0 {
			positiveSamples++
		}
		previous = finished
	}
	runtime.KeepAlive(sum)
	if positiveSamples == 0 {
		t.Fatal("all short real operations measured zero")
	}
	if Since(previous) < 0 {
		t.Fatal("Since does not use the same clock")
	}
	// GC の UnixNano や JSON 日時と同じ壁時計の範囲にあることを確認する。
	wallDifference := time.Since(Now().Round(0))
	if wallDifference.Abs() > time.Second {
		t.Fatalf("timer wall origin differs from system clock: %s", wallDifference)
	}
	t.Logf("backend=%s frequency=%d Hz positive short samples=%d/100", metadata.Backend, metadata.CounterFrequencyHz, positiveSamples)
}
