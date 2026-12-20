// 負荷計測用マップとスポーン位置の生成を検証するテスト。

package simulation

import (
	"bytes"
	"fmt"
	"math"
	"os"
	"reflect"
	"strings"
	"testing"
)

func benchmarkSpawns(t *testing.T, source []byte) (MapData, []Vec3) {
	t.Helper()
	world, err := ParseMap(source)
	if err != nil {
		t.Fatal(err)
	}
	var positions []Vec3
	for _, object := range world.Objects {
		if object.Type == PlayerSpawnObject {
			positions = append(positions, object.Position)
		}
	}
	return world, positions
}

func TestBenchmarkFlatProfiles(t *testing.T) {
	for _, profile := range []string{"compact", "uniform", "groups"} {
		t.Run(profile, func(t *testing.T) {
			source, err := BenchmarkMapSource(nil, true, profile, 100, 42)
			if err != nil {
				t.Fatal(err)
			}
			again, err := BenchmarkMapSource(nil, true, profile, 100, 42)
			if err != nil {
				t.Fatal(err)
			}
			if !bytes.Equal(source, again) {
				t.Fatal("same seed did not preserve source bytes")
			}
			different, err := BenchmarkMapSource(nil, true, profile, 100, 43)
			if err != nil {
				t.Fatal(err)
			}
			if bytes.Equal(source, different) {
				t.Fatal("different seed did not change placement")
			}
			world, positions := benchmarkSpawns(t, source)
			if len(world.Objects) != 101 {
				t.Fatalf("flat map contains obstacles or missing objects: %d", len(world.Objects))
			}
			if len(positions) != 100 {
				t.Fatalf("spawn count = %d", len(positions))
			}
			floor, err := findBenchmarkFloor(world)
			if err != nil {
				t.Fatal(err)
			}
			if floor != (benchmarkFloor{-250, 250, -250, 250, 0}) {
				t.Fatalf("wrong flat dimensions: %+v", floor)
			}
			minimum, maximum := positions[0], positions[0]
			for _, position := range positions {
				for _, axis := range []int{0, 2} {
					if math.Abs(float64(position[axis])) > 248 {
						t.Fatalf("spawn outside safe floor bounds: %v", position)
					}
					minimum[axis] = min(minimum[axis], position[axis])
					maximum[axis] = max(maximum[axis], position[axis])
				}
				if math.Abs(float64(position[1])-1.05) > 0.00001 {
					t.Fatalf("spawn height does not include body height: %v", position)
				}
			}
			if profile == "uniform" {
				for _, axis := range []int{0, 2} {
					if maximum[axis]-minimum[axis] < 400 {
						t.Fatal("uniform placement did not cover the floor")
					}
				}
			}
			if profile == "compact" {
				assertBenchmarkDiameter(t, positions, 2.0001)
			}
			if profile == "groups" {
				for index := 0; index < 100; index += 10 {
					assertBenchmarkDiameter(t, positions[index:index+10], 6.0001)
				}
				if maximum[0]-minimum[0] < 300 {
					t.Fatal("groups did not spread across the floor")
				}
			}
		})
	}
}

func assertBenchmarkDiameter(t *testing.T, positions []Vec3, maximum float64) {
	t.Helper()
	for _, first := range positions {
		for _, second := range positions {
			distance := math.Hypot(float64(first[0]-second[0]), float64(first[2]-second[2]))
			if distance > maximum {
				t.Fatalf("placement diameter %g exceeds %g", distance, maximum)
			}
		}
	}
}

func TestBenchmarkPreservesDefaultObjects(t *testing.T) {
	// リポジトリ内の実マップで、障害物を消して負荷を軽くしていないことを確認する。
	source, err := os.ReadFile("testdata/movement/Default.hkmap")
	if err != nil {
		t.Fatal(err)
	}
	original, _ := benchmarkSpawns(t, source)
	generated, err := BenchmarkMapSource(source, false, "uniform", 100, 123)
	if err != nil {
		t.Fatal(err)
	}
	world, positions := benchmarkSpawns(t, generated)
	if len(positions) != 100 {
		t.Fatalf("spawn count = %d", len(positions))
	}
	if world.Name != original.Name {
		t.Fatal("map name changed")
	}
	var before, after []MapObject
	for _, object := range original.Objects {
		if object.Type != PlayerSpawnObject {
			before = append(before, object)
		}
	}
	for _, object := range world.Objects {
		if object.Type != PlayerSpawnObject {
			after = append(after, object)
		}
	}
	if !reflect.DeepEqual(before, after) {
		t.Fatal("normal world objects changed")
	}
	for _, line := range bytes.Split(source, []byte("\n")) {
		if bytes.Contains(line, []byte(" PlayerSpawn ")) {
			continue
		}
		if !bytes.Contains(generated, line) {
			t.Fatalf("original row lost: %s", line)
		}
	}
	floor, err := findBenchmarkFloor(world)
	if err != nil {
		t.Fatal(err)
	}
	if math.Abs(floor.maxX-floor.minX-60) > 0.0001 {
		t.Fatalf("Default X width: %+v", floor)
	}
	if math.Abs(floor.maxZ-floor.minZ-60) > 0.0001 {
		t.Fatalf("Default Z width: %+v", floor)
	}
}

func TestBenchmarkMapVersionsAndQuotedTokens(t *testing.T) {
	for version := 1; version <= 5; version++ {
		t.Run(fmt.Sprint(version), func(t *testing.T) {
			header := fmt.Sprintf("HKMAP %d map_name \"PlayerSpawn object \\\"quoted\\\"\"\n", version)
			if version >= 4 {
				header += "lighting 0 1 -1 1 1 1 1 1 1 1 0.25 32 0.3 0\n"
			}
			tail := ""
			if version >= 2 {
				tail += " 1"
			}
			if version >= 3 {
				tail += " \"\""
			}
			if version >= 5 {
				tail += " 1 0 0 0 0.5 0.5 0.5"
			}
			floor := "object \"floor PlayerSpawn\" Box 0 -0.5 0 0 0 0 60 1 60 1 1 1" + tail
			spawn := "object \"old spawn\" PlayerSpawn\n0 1 0 0 0 0 1 1 1 1 1 1" + tail
			source := []byte(header + floor + " " + spawn)
			generated, err := BenchmarkMapSource(source, false, "groups", 21, 7)
			if err != nil {
				t.Fatal(err)
			}
			_, positions := benchmarkSpawns(t, generated)
			if len(positions) != 21 {
				t.Fatalf("spawn count = %d", len(positions))
			}
			if !bytes.Contains(generated, []byte(header+floor)) {
				t.Fatal("non-spawn text was modified")
			}
			if bytes.Contains(generated, []byte("old spawn")) {
				t.Fatal("old spawn was retained")
			}
		})
	}
}

func TestBenchmarkRejectsInvalidInputs(t *testing.T) {
	for _, count := range []int{0, -1, 129} {
		if _, err := BenchmarkMapSource(nil, true, "compact", count, 1); err == nil {
			t.Fatalf("invalid count %d accepted", count)
		}
	}
	if _, err := BenchmarkMapSource(nil, true, "other", 100, 1); err == nil {
		t.Fatal("unknown profile accepted")
	}
	if _, err := BenchmarkMapSource([]byte("invalid"), false, "uniform", 100, 1); err == nil {
		t.Fatal("invalid source accepted")
	}
	noFloor := strings.Replace(benchmarkFlatMap, "500 1 500", "5 1 5", 1)
	if _, err := BenchmarkMapSource([]byte(noFloor), false, "groups", 100, 1); err == nil {
		t.Fatal("unsafe small floor accepted")
	}
}
