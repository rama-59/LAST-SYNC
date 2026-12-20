package server

import (
	"math"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"testing"

	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
)

// TestShaleDeltaStart は実際の100人分の配置、リング候補、装飾、初期位置間の視線を検査する。
func TestShaleDeltaStart(t *testing.T) {
	s := prepareModeTestWorkerOnMap(t, battleRoyale, "shale-delta-100")
	if len(s.players) != 100 || len(s.spawns) != 100 || len(s.ringCenters()) != 100 || len(s.mapManifest.Models) != 3 {
		t.Fatal("unexpected players, spawns, ring candidates or assets")
	}
	for _, file := range s.mapManifest.Models {
		for _, suffix := range []string{".obj", ".mtl"} {
			path := filepath.Join("../..", file[:len(file)-len(filepath.Ext(file))]+suffix)
			if _, err := os.Stat(path); err != nil {
				t.Fatal(err)
			}
		}
	}
	nearest := math.Inf(1)
	ids := s.sortedPlayerIDs()
	for i, id := range ids {
		a := s.players[id].motion.Position
		if a != s.spawns[i].Position {
			t.Fatal("incorrect start", id, a)
		}
		a[1] += .65
		for _, other := range ids[:i] {
			b := s.players[other].motion.Position
			dx, dz := b[0]-a[0], b[2]-a[2]
			distance := math.Hypot(float64(dx), float64(dz))
			nearest = math.Min(distance, nearest)
			if distance < 26 || !s.field.Raycast(a, simulation.Vec3{dx, 0, dz}, float32(distance)).Found {
				t.Fatalf("exposed or crowded starts %d %d: %.1f m", id, other, distance)
			}
		}
	}
	t.Logf("100 starts, 4950 occluded pairs, nearest %.1fm", nearest)
}

// TestShaleDeltaSightlines は両方で歩ける同一地点から同一方位の見通しを比較する。
func TestShaleDeltaSightlines(t *testing.T) {
	fields := []*simulation.Field{}
	for _, name := range []string{"CopperBasin100", "ShaleDelta100"} {
		world, err := simulation.LoadMap("../../Data/Maps/" + name + ".hkmap")
		if err != nil {
			t.Fatal(err)
		}
		fields = append(fields, simulation.BuildField(world, simulation.DefaultBody()))
	}
	var lengths [2][]float32
	for x := -208; x <= 208; x += 16 {
		for z := -144; z <= 144; z += 16 {
			p := simulation.Vec3{float32(x), 1.00003, float32(z)}
			valid := true
			for _, field := range fields {
				contact := field.Move(p, simulation.Vec3{})
				if !contact.Grounded || contact.Ceiling || field.OverlapsBody(contact.Position) || math.Abs(float64(contact.Position[1]-p[1])) > .01 || contact.Position[0] != p[0] || contact.Position[2] != p[2] {
					valid = false
					break
				}
			}
			if !valid {
				continue
			}
			p[1] += .65
			for degrees := 0; degrees < 360; degrees += 15 {
				a := float64(degrees) * math.Pi / 180
				dir := simulation.Vec3{float32(math.Cos(a)), 0, float32(math.Sin(a))}
				for i, field := range fields {
					hit := field.Raycast(p, dir, 900)
					if !hit.Found {
						t.Fatalf("unbounded map %d %v %d", i, p, degrees)
					}
					lengths[i] = append(lengths[i], hit.Distance)
				}
			}
		}
	}
	n := len(lengths[0])
	if n < 2400 {
		t.Fatalf("insufficient samples: %d", n)
	}
	for i, row := range lengths {
		sort.Slice(row, func(a, b int) bool { return row[a] < row[b] })
		t.Logf("map %d: %d samples median %.1f m p95 %.1f m max %.1f m", i, n, row[n/2], row[95*n/100], row[n-1])
	}
	if lengths[1][95*n/100] >= lengths[0][95*n/100] {
		t.Fatal("long sightlines not reduced")
	}
}

// TestShaleDeltaRamps は20本の坂を通常移動で上り、同じ坂を歩いて戻れることを確認する。
func TestShaleDeltaRamps(t *testing.T) {
	world, err := simulation.LoadMap("../../Data/Maps/ShaleDelta100.hkmap")
	if err != nil {
		t.Fatal(err)
	}
	field := simulation.BuildField(world, simulation.DefaultBody())
	count := 0
	for _, o := range world.Objects {
		if !strings.Contains(o.Name, "Ramp") {
			continue
		}
		count++
		pitch := float64(o.RotationDegrees[0]) * math.Pi / 180
		yaw := float64(o.RotationDegrees[1]) * math.Pi / 180
		run := float64(o.Scale[2]) * math.Cos(pitch)
		rise := float64(o.Scale[2])*math.Abs(math.Sin(pitch)) - .08
		sign := math.Copysign(1, pitch)
		dx, dz := float32(sign*math.Sin(yaw)), float32(sign*math.Cos(yaw))
		start := simulation.Vec3{o.Position[0] + dx*float32(run/2+1.1), 1.00003, o.Position[2] + dz*float32(run/2+1.1)}
		motion := simulation.Motion{Position: start}
		for _, direction := range []float32{-1, 1} {
			target := start
			if direction < 0 {
				target[0] -= dx * float32(run+1.55)
				target[1] += float32(rise)
				target[2] -= dz * float32(run+1.55)
			}
			for i := 0; i < 600 && math.Hypot(float64(motion.Position[0]-target[0]), float64(motion.Position[2]-target[2])) > .09; i++ {
				motion.Apply(protocol.Command{Move: simulation.Vec3{dx * direction, 0, dz * direction}}, 1.0/60, field)
			}
			if !motion.Grounded || math.Abs(float64(motion.Position[1]-target[1])) > .12 || math.Hypot(float64(motion.Position[0]-target[0]), float64(motion.Position[2]-target[2])) > .1 {
				t.Fatal(o.Name, motion.Position, target)
			}
		}
	}
	if count != 20 {
		t.Fatal(count)
	}
}
