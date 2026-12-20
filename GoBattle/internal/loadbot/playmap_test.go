package loadbot

import (
	"os"
	"path/filepath"
	"testing"
	"time"

	"hkframework/battle/simulation"
)

// loadPlayMapFixture は衝突形状と体寸法を揃えた小さな歩行試験マップを作ります。
func loadPlayMapFixture(t *testing.T, obstacles string) *PlayMap {
	t.Helper()
	dir := t.TempDir()
	if err := os.MkdirAll(filepath.Join(dir, "Maps"), 0700); err != nil {
		t.Fatal(err)
	}
	if err := os.MkdirAll(filepath.Join(dir, "Settings"), 0700); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(dir, "Settings/PlayerBody.hksettings"), []byte("HKPLAYERBODY_SETTINGS 1\ncapsule_radius 0.4\ncapsule_half_height 1\n"), 0600); err != nil {
		t.Fatal(err)
	}
	path := filepath.Join(dir, "Maps/Map.hkmap")
	data := "HKMAP 5\nmap_name \"Navigation\"\nlighting 0 -1 0 1 1 1 1 1 1 1 0.2 32 1 1\n" +
		"object \"Floor\" Box 0 -0.5 0 0 0 0 40 1 40 1 1 1 1 \"\" 1 0 0 0 0.5 0.5 0.5\n" +
		obstacles +
		"object \"Spawn\" PlayerSpawn -8 1.00003 0 0 0 0 1 1 1 1 1 1 0 \"\" 0 0 0 0 0.5 0.5 0.5\n"
	if err := os.WriteFile(path, []byte(data), 0600); err != nil {
		t.Fatal(err)
	}
	m, err := LoadPlayMap(path)
	if err != nil {
		t.Fatal(err)
	}
	return m
}

// TestPlayMapWallAndDetour は壁越しの索敵を拒否し、実カプセル衝突で壁の脇を通れることを確認します。
func TestPlayMapWallAndDetour(t *testing.T) {
	m := loadPlayMapFixture(t, "object \"Wall\" Box 0 2 0 0 0 0 2 4 10 1 1 1 0 \"\" 1 0 0 0 0.5 0.5 0.5\n")
	start, goal := simulation.Vec3{-8, 1.00003, 0}, simulation.Vec3{8, 1.00003, 0}
	if m.CanSee(start, goal) || !m.CanSee(start, simulation.Vec3{-8, 1, 10}) {
		t.Fatal("wall line of sight")
	}
	walkPlayRoute(t, m, start, goal, 20)
}

// TestPlayMapRingGoalFallback は安置中心が大きな建物や孤立床でも到達可能な円内の床へ移動します。
func TestPlayMapRingGoalFallback(t *testing.T) {
	tests := []struct {
		name, obstacle string
		from, center   simulation.Vec3
		radius         float32
	}{
		{"building", "object \"Building\" Box 0 3 0 0 0 0 20 6 20 1 1 1 0 \"\" 1 0 0 0 0.5 0.5 0.5\n",
			simulation.Vec3{-16, 1.00003, 0}, simulation.Vec3{0, 0, 0}, 12},
		{"disconnected-floor", "object \"Divider\" Box 0 2 0 0 0 0 2 4 40 1 1 1 0 \"\" 1 0 0 0 0.5 0.5 0.5\n",
			simulation.Vec3{-8, 1.00003, 0}, simulation.Vec3{8, 0, 0}, 12},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			m := loadPlayMapFixture(t, test.obstacle)
			position := test.from
			var route PlayRoute
			var input [3]float32
			for tick := 0; tick < 12*60; tick++ {
				if tick%12 == 0 {
					input = m.Direction(position, test.center, &route)
				}
				position = m.field.Move(position, simulation.Vec3{input[0] * 5 / 60, 0, input[2] * 5 / 60}).Position
			}
			if horizontalDistance(position, test.center) >= test.radius || m.field.OverlapsBody(position) {
				t.Fatalf("bot did not reach safe floor: position=%v center=%v radius=%v", position, test.center, test.radius)
			}
			if route.selectedComponent != m.components[m.startNode(test.from)] {
				t.Fatal("fallback selected another component")
			}
			// 中心が移った後はキャッシュを更新し、新しい円内の床へ向かいます。
			nextCenter := simulation.Vec3{-16, 0, 12}
			for tick := 0; tick < 12*60; tick++ {
				if tick%12 == 0 {
					input = m.Direction(position, nextCenter, &route)
				}
				position = m.field.Move(position, simulation.Vec3{input[0] * 5 / 60, 0, input[2] * 5 / 60}).Position
			}
			if horizontalDistance(position, nextCenter) > 1 {
				t.Fatalf("moving ring retained old destination: %v", position)
			}
		})
	}
}

// walkPlayRoute は入力を5Hzで更新し、既存のカプセル移動を60Hzで進めて到達を検証します。
func walkPlayRoute(t *testing.T, m *PlayMap, start, goal simulation.Vec3, seconds int) {
	t.Helper()
	position := start
	var route PlayRoute
	var input [3]float32
	for tick := 0; tick < seconds*60; tick++ {
		if horizontalDistance(position, goal) < 1 {
			return
		}
		if tick%12 == 0 {
			input = m.Direction(position, goal, &route)
		}
		contact := m.field.Move(position, simulation.Vec3{input[0] * 5 / 60, 0, input[2] * 5 / 60})
		position = contact.Position
	}
	t.Fatalf("route did not arrive: from=%v goal=%v stopped=%v points=%d next=%d", start, goal, position, len(route.points), route.next)
}

// TestPlayMapProductionGroundRoutes は実マップの出現地点から道路・遮蔽の間を通れることを確認します。
func TestPlayMapProductionGroundRoutes(t *testing.T) {
	for _, name := range []string{"CopperYard", "CopperBasin100", "ShaleDelta100"} {
		t.Run(name, func(t *testing.T) {
			path := filepath.Join("../../../Data/Maps", name+".hkmap")
			started := time.Now()
			m, err := LoadPlayMap(path)
			if err != nil {
				t.Fatal(err)
			}
			t.Logf("build=%v nodes=%d", time.Since(started), len(m.points))
			world, err := simulation.LoadMap(path)
			if err != nil || world.Fingerprint(m.field.Body) != m.Fingerprint {
				t.Fatal("fingerprint differs", err)
			}
			var spawns []simulation.Vec3
			for _, object := range world.Objects {
				if object.Type == simulation.PlayerSpawnObject {
					spawns = append(spawns, object.Position)
				}
			}
			goal := spawns[len(spawns)-1]
			started = time.Now()
			goalIndex := m.closest(goal)
			for _, spawn := range spawns {
				if len(m.findPath(spawn, goalIndex)) == 0 {
					t.Fatalf("spawn disconnected: %v to %v", spawn, goal)
				}
			}
			t.Logf("%d paths=%v", len(spawns), time.Since(started))
			walkPlayRoute(t, m, spawns[0], goal, 220)
		})
	}
}
