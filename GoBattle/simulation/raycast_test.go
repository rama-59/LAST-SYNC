// プレイヤーに対するレイ判定と過去状態の参照を検証するテスト。

package simulation

import (
	"math"
	"testing"
)

func TestHistoryAndRaycastPrecision(t *testing.T) {
	for _, tick := range []uint32{1000, 16777217, 25830379, 4000000001} {
		history := History{}
		history.Record(3, Sample{tick, Vec3{0, 0, 5}, 0, 1, 0, true})
		history.Record(3, Sample{tick + 2, Vec3{4, 0, 5}, 0, 1, 0, true})
		sample, ok := history.At(3, float64(tick)+.5)
		if !ok {
			t.Fatal("missing history")
		}
		if sample.Position[0] != 1 {
			t.Fatal("fractional time lost", tick, sample)
		}
		body := PlayerBody{.4, 1}
		hit := RaycastPlayers(Vec3{1, 0, 0}, Vec3{0, 0, 1}, 10, &history, float64(tick)+.5, 2, body)
		if !hit.Found {
			t.Fatal("historical hit missing", tick)
		}
		if hit.ClientID != 3 {
			t.Fatal("identity changed")
		}
		if math.Abs(float64(hit.Distance-4.6)) > .0001 {
			t.Fatal(hit.Distance)
		}
		miss := RaycastPlayers(Vec3{}, Vec3{0, 0, 1}, 10, &history, float64(tick)+.5, 2, body)
		if miss.Found {
			t.Fatal("trailing ray hit")
		}
		history.Record(3, Sample{tick + 4, Vec3{8, 0, 5}, 0, 2, 0, true})
		sample, _ = history.At(3, float64(tick)+2.5)
		if sample.Position[0] != 4 {
			t.Fatal("interpolated across respawn")
		}
	}
}

func TestHistoryCapacityAndCorrections(t *testing.T) {
	history := History{}
	for tick := uint32(0); tick < 80; tick++ {
		history.Record(2, Sample{tick, Vec3{float32(tick), 0, 0}, 0, 1, 0, true})
	}
	if history.Count(2) != 64 {
		t.Fatal(history.Count(2))
	}
	sample, _ := history.At(2, -10)
	if sample.Tick != 16 {
		t.Fatal(sample.Tick)
	}
	history.Record(2, Sample{70, Vec3{999, 0, 0}, 0, 1, 0, true})
	sample, _ = history.At(2, 70)
	if sample.Position[0] != 999 {
		t.Fatal("historical correction lost")
	}
	history.Record(2, Sample{1, Vec3{}, 0, 1, 0, true})
	if history.Count(2) != 64 {
		t.Fatal("inserted stale tick")
	}
	history.Forget(2)
	if history.Count(2) != 0 {
		t.Fatal("disconnect cleanup")
	}
}

func TestRaycastBoundaries(t *testing.T) {
	history := History{}
	history.Record(2, Sample{10, Vec3{0, 0, 1}, 0, 1, 0, true})
	history.Record(3, Sample{10, Vec3{0, 0, 5}, 0, 1, 0, false})
	history.Record(4, Sample{10, Vec3{0, 0, 10}, 0, 1, 0, true})
	body := PlayerBody{.4, 1}
	hit := RaycastPlayers(Vec3{}, Vec3{0, 0, 1}, 10, &history, 10, 2, body)
	if hit.ClientID != 4 {
		t.Fatal("self/dead exclusion failed", hit)
	}
	if RaycastPlayers(Vec3{}, Vec3{}, 10, &history, 10, 2, body).Found {
		t.Fatal("zero direction")
	}
	if RaycastPlayers(Vec3{}, Vec3{0, 0, 1}, 9.5, &history, 10, 2, body).Found {
		t.Fatal("out of range")
	}
	if RaycastPlayers(Vec3{.41, 0, 0}, Vec3{0, 0, 1}, 10, &history, 10, 2, body).Found {
		t.Fatal("old projectile radius added")
	}
	if ClampRewind(20, 15) != 15 {
		t.Fatal("rewind limit")
	}
	if ClampRewind(float32(math.NaN()), 15) != 0 {
		t.Fatal("NaN rewind")
	}
}

// TestCrouchHistory は過去の立位と現在のしゃがみで同じ高さの判定が変わることを確認する。
func TestCrouchHistory(t *testing.T) {
	var history History
	for tick := uint32(0); tick <= 24; tick++ {
		history.Record(3, Sample{Tick: tick + 1, Position: Vec3{0, 1, 5}, Alive: true, CrouchStep: float32(min(tick, 24-tick))})
	}
	for _, tick := range []float64{1, 6.75, 7.25, 13, 18.75, 19.25, 25} {
		hit := RaycastPlayers(Vec3{0, 1.65, 0}, Vec3{0, 0, 1}, 10, &history, tick, 2, DefaultBody())
		if hit.Found != (tick < 7 || tick > 19) {
			t.Fatal(tick, hit)
		}
	}
}
