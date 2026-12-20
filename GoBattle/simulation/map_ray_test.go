// マップ形状に対するレイ判定を検証するテスト。

package simulation

import (
	"math"
	"testing"
)

func TestMapRayRotationInsideAndRange(t *testing.T) {
	world := MapData{Objects: []MapObject{{Collision: true, Position: Vec3{0, 0, 10}, RotationDegrees: Vec3{0, 45, 0}, Scale: Vec3{1, 1, 1}, CollisionHalf: Vec3{2, 2, .5}}}}
	field := BuildField(world, DefaultBody())
	hit := field.Raycast(Vec3{}, Vec3{0, 0, 1}, 300)
	if !hit.Found {
		t.Fatal("rotated OBB missed")
	}
	if math.Abs(float64(hit.Distance)-(10-math.Sqrt(.5))) > .00001 {
		t.Fatal("rotation distance", hit.Distance)
	}
	if field.Raycast(Vec3{}, Vec3{0, 0, 1}, 9).Found {
		t.Fatal("hit outside range")
	}
	inside := field.Raycast(Vec3{0, 0, 10}, Vec3{0, 0, 1}, 300)
	if !inside.Found {
		t.Fatal("inside OBB missed")
	}
	if inside.Distance != 0 {
		t.Fatal("inside origin must have zero distance")
	}
	world.Objects[0].Collision = false
	if BuildField(world, DefaultBody()).Raycast(Vec3{}, Vec3{0, 0, 1}, 300).Found {
		t.Fatal("disabled map collider included")
	}
}
