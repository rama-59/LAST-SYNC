// プレイヤーの移動と身体設定を検証するテスト。

package simulation

import (
	"encoding/json"
	"math"
	"os"
	"path/filepath"
	"testing"

	"hkframework/battle/protocol"
)

func movementInput(tick int) protocol.Command {
	command := protocol.Command{}
	switch (tick / 60) % 4 {
	case 0:
		command.Move[0] = 1
	case 1:
		command.Move[2] = 1
	case 2:
		command.Move[0] = -.70710677
		command.Move[2] = -.70710677
	}
	if tick%90 == 0 {
		command.Buttons = 1
	}
	return command
}

// 正規の入力はそのまま通り、改造された巨大な入力だけが上限に縮められることを確認する。
func TestLimitMove(t *testing.T) {
	// 斜め入力も正規クライアントと同じ長さに揃える
	diagonal := limitMove([3]float32{1, 0, 1})
	if absolute(magnitude(diagonal)-1) > .0001 || diagonal[0] != diagonal[2] {
		t.Fatal("diagonal input was not normalized", diagonal)
	}

	// 巨大な入力は、向きを保ったまま上限の長さになる
	huge := limitMove([3]float32{1000, 0, 0})
	length := float32(math.Hypot(float64(huge[0]), float64(huge[2])))
	if length > maximumMoveLength+0.0001 {
		t.Fatal("huge input was not limited", length)
	}
	if huge[2] != 0 {
		t.Fatal("direction changed")
	}

	// 無限大は動かさない
	infinite := limitMove([3]float32{float32(math.Inf(1)), 0, 0})
	if infinite[0] != 0 || infinite[2] != 0 {
		t.Fatal("infinite input leaked through", infinite)
	}
}

// TestMovementGoldenFixtures は保存済みの入力と軌跡を使い、マップ編集と独立して移動計算の回帰を検出する。
func TestMovementGoldenFixtures(t *testing.T) {
	var fixture struct {
		Body [2]float32
		Maps []struct {
			Path         string
			Fingerprint  uint64
			Colliders    int
			Trajectories []struct {
				Start   Vec3
				Samples [][5]float32
			}
		}
	}
	data, err := os.ReadFile("testdata/movement-cpp.json")
	if err != nil {
		t.Fatal(err)
	}
	if err = json.Unmarshal(data, &fixture); err != nil {
		t.Fatal(err)
	}
	body, err := LoadBody("testdata/movement/PlayerBody.hksettings")
	if err != nil {
		t.Fatal(err)
	}
	if body != (PlayerBody{fixture.Body[0], fixture.Body[1]}) {
		t.Fatal("golden body settings differ", body)
	}
	maximumError := float32(0)
	sampleCount := 0
	for _, expectedMap := range fixture.Maps {
		// JSON の path は生成元の記録。入力は生成時点のスナップショットへ固定する。
		world, err := LoadMap(filepath.Join("testdata/movement", filepath.Base(expectedMap.Path)))
		if err != nil {
			t.Fatal(expectedMap.Path, err)
		}
		if hash := world.Fingerprint(body); hash != expectedMap.Fingerprint {
			t.Fatalf("%s fingerprint: got %d want %d", expectedMap.Path, hash, expectedMap.Fingerprint)
		}
		field := BuildField(world, body)
		if len(field.boxes) != expectedMap.Colliders {
			t.Fatal("collider count differs", expectedMap.Path)
		}
		for trajectoryIndex, trajectory := range expectedMap.Trajectories {
			motion := Motion{Position: trajectory.Start}
			for tick, expected := range trajectory.Samples {
				motion.Apply(movementInput(tick), float32(1)/60, field)
				actual := [4]float32{motion.Position[0], motion.Position[1], motion.Position[2], motion.VerticalVelocity}
				for axis, value := range actual {
					difference := absolute(value - expected[axis])
					if difference > maximumError {
						maximumError = difference
					}
					if difference > .0002 {
						t.Fatalf("%s trajectory=%d tick=%d component=%d got=%.9g want=%.9g", expectedMap.Path, trajectoryIndex, tick, axis, value, expected[axis])
					}
				}
				if motion.Grounded != (expected[4] != 0) {
					t.Fatalf("%s trajectory=%d tick=%d grounded differs", expectedMap.Path, trajectoryIndex, tick)
				}
				sampleCount++
			}
		}
	}
	t.Logf("golden maps=%d samples=%d maximum position/velocity difference=%g", len(fixture.Maps), sampleCount, maximumError)
}

// TestShippedMapsLoad は配布中のマップと体寸法も独立して読み、基準データへの固定で検査対象から落ちないようにする。
func TestShippedMapsLoad(t *testing.T) {
	body, err := LoadBody("../../Data/Settings/PlayerBody.hksettings")
	if err != nil {
		t.Fatal(err)
	}
	paths, err := filepath.Glob("../../Data/Maps/*.hkmap")
	if err != nil || len(paths) == 0 {
		t.Fatalf("shipped maps missing: %v", err)
	}
	for _, path := range paths {
		t.Run(filepath.Base(path), func(t *testing.T) {
			world, err := LoadMap(path)
			if err != nil {
				t.Fatal(err)
			}
			if len(world.Objects) == 0 || len(BuildField(world, body).boxes) == 0 {
				t.Fatal("shipped map has no collision objects")
			}
		})
	}
}

func TestMapVersionsAndInvalidValues(t *testing.T) {
	legacy := `HKMAP 1 map_name "quoted name" object "spawn" PlayerSpawn 0 1 0 0 0 0 1 1 1 1 1 1`
	world, err := ParseMap([]byte(legacy))
	if err != nil {
		t.Fatal(err)
	}
	object := world.Objects[0]
	if !object.Ground {
		t.Fatal("legacy ground default changed")
	}
	if !object.Collision {
		t.Fatal("legacy collision default changed")
	}
	if object.CollisionHalf != (Vec3{.5, .5, .5}) {
		t.Fatal(object)
	}
	before := world.Fingerprint(DefaultBody())
	world.Objects[0].Position[0] = float32(math.Copysign(0, -1))
	if world.Fingerprint(DefaultBody()) != before {
		t.Fatal("negative zero hash differs")
	}
	for _, data := range []string{"HKMAP 0", `HKMAP 1 map_name "unfinished`, legacy + " unexpected", `HKMAP 1 map_name x object x Box NaN 0 0 0 0 0 1 1 1 1 1 1`, `HKMAP 1 map_name x object x Box 0 0 0 0 0 0 0 1 1 1 1 1`} {
		if _, err := ParseMap([]byte(data)); err == nil {
			t.Fatal("invalid map accepted", data)
		}
	}
}

// movementBox は床・遮蔽・天井を同じ寸法規則で作る。
func movementBox(center, size Vec3, floor bool) MapObject {
	return MapObject{Position: center, Scale: size, Collision: true, Ground: floor, CollisionHalf: Vec3{.5, .5, .5}}
}

// TestCrouchTransition は途中での反転、足元の固定、両端と中間の高さを検証する。
func TestCrouchTransition(t *testing.T) {
	floor := movementBox(Vec3{0, -.5, 0}, Vec3{40, 1, 40}, true)
	field := BuildField(MapData{Objects: []MapObject{floor}}, DefaultBody())
	m := Motion{Position: Vec3{0, 1, 0}}
	for _, target := range []int{6, 3, 12, 0} {
		for int(m.CrouchStep) != target {
			cmd := protocol.Command{}
			want := int(m.CrouchStep) - 1
			if int(m.CrouchStep) < target {
				cmd.Buttons = protocol.ButtonCrouch
				want += 2
			}
			m.Apply(cmd, 1.0/60, field)
			center, shape := field.Body.Posture(m.Position, float32(m.CrouchStep))
			if int(m.CrouchStep) != want || !m.Grounded || absolute(center[1]-shape.HalfHeight) > .0001 {
				t.Fatal(want, m, center, shape)
			}
			if expected, ok := map[int]float32{0: 1, 3: .9453125, 6: .825, 12: .65}[want]; ok && absolute(shape.HalfHeight-expected) > .00001 {
				t.Fatal(want, shape)
			}
		}
	}
}

// TestPostureSpeedAndClearance は速度、優先順位、低い天井下での立ち上がり制限を確認する。
func TestPostureSpeedAndClearance(t *testing.T) {
	floor := movementBox(Vec3{0, -.5, 0}, Vec3{40, 1, 40}, true)
	field := BuildField(MapData{Objects: []MapObject{floor}}, DefaultBody())
	for _, tc := range []struct {
		buttons byte
		speed   float32
	}{
		{0, 5}, {protocol.ButtonAim, 3}, {protocol.ButtonSprint | protocol.ButtonAim, 7.5},
		{protocol.ButtonCrouch | protocol.ButtonSprint | protocol.ButtonJump, 2.5},
	} {
		m := Motion{Position: Vec3{0, 1, 0}}
		for i := 0; i < 60; i++ {
			m.Apply(protocol.Command{Buttons: tc.buttons, Move: Vec3{1, 0, 1}}, 1.0/60, field)
		}
		if absolute(magnitude(subtract(m.Position, Vec3{0, 1, 0}))-tc.speed) > .001 || !m.Grounded {
			t.Fatalf("buttons %d motion %+v", tc.buttons, m)
		}
	}
	roof := movementBox(Vec3{0, 1.65, 0}, Vec3{2, .3, 3}, false)
	field = BuildField(MapData{Objects: []MapObject{floor, roof}}, DefaultBody())
	m := Motion{Position: Vec3{-2, 1, 0}}
	for i := 0; i < 48; i++ {
		m.Apply(protocol.Command{Buttons: protocol.ButtonCrouch, Move: Vec3{1, 0, 0}}, 1.0/60, field)
	}
	m.Apply(protocol.Command{}, 1.0/60, field)
	if !m.Crouching || absolute(m.Position[0]) > .001 || absolute(m.Position[1]-1) > .001 {
		t.Fatal("stood into ceiling or moved feet", m)
	}
	for i := 0; i < 48; i++ {
		m.Apply(protocol.Command{Move: Vec3{1, 0, 0}}, 1.0/60, field)
	}
	if m.Crouching || m.Position[0] < 1.5 || !m.Grounded {
		t.Fatal("failed to stand after exit", m)
	}
}

// TestSprintVault は低い遮蔽だけを跳び越え、高い壁や頭上の障害物で自動跳躍しないことを確認する。
func TestSprintVault(t *testing.T) {
	for _, tc := range []struct {
		height      float32
		roof, vault bool
	}{{1.1, false, true}, {1.4, false, true}, {2.6, false, false}, {1.1, true, false}} {
		objects := []MapObject{movementBox(Vec3{0, -.5, 0}, Vec3{40, 1, 40}, true), movementBox(Vec3{0, tc.height / 2, 0}, Vec3{1.4, tc.height, 5}, false)}
		if tc.roof {
			objects = append(objects, movementBox(Vec3{0, 2.4, 0}, Vec3{8, .2, 5}, false))
		}
		field := BuildField(MapData{Objects: objects}, DefaultBody())
		m := Motion{Position: Vec3{-3, 1, 0}}
		for i := 0; i < 80; i++ {
			m.Apply(protocol.Command{Buttons: protocol.ButtonSprint, Move: Vec3{1, 0, 0}}, 1.0/60, field)
			if !tc.vault && m.Position[1] > 1.01 {
				t.Fatalf("unexpected vault %+v %+v", tc, m)
			}
		}
		if (m.Position[0] > 1.1) != tc.vault {
			t.Fatalf("vault %+v %+v", tc, m)
		}
	}
}

// TestSprintSlope は歩ける上り坂の途中で自動ジャンプが出ないことを確認する。
func TestSprintSlope(t *testing.T) {
	ramp := movementBox(Vec3{0, -.5, 0}, Vec3{12, 1, 6}, true)
	ramp.RotationDegrees[2] = 12
	field := BuildField(MapData{Objects: []MapObject{ramp}}, DefaultBody())
	m := Motion{Position: Vec3{0, 1, 0}}
	for i := 0; i < 24; i++ {
		m.Apply(protocol.Command{Move: Vec3{1, 0, 0}, Buttons: protocol.ButtonSprint}, 1.0/60, field)
		if !m.Grounded || m.VerticalVelocity > 0 {
			t.Fatalf("jumped on slope: %+v", m)
		}
	}
	if m.Position[1] < 1.4 {
		t.Fatal("expected uphill traversal", m.Position)
	}
}
