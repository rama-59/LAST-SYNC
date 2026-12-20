package simulation

import (
	"hkframework/battle/protocol"
	"math"
	"os"
	"strings"
	"testing"
)

func TestCopperBasin100Layout(t *testing.T) {
	raw, err := os.ReadFile("../../Data/Maps/CopperBasin100.hkmap")
	if err != nil {
		t.Fatal(err)
	}
	world, err := ParseMap(raw)
	if err != nil {
		t.Fatal(err)
	}
	if len(raw) > 256*1024 || len(world.Objects) > 1024 {
		t.Fatal("distribution budget exceeded")
	}
	field := BuildField(world, DefaultBody())
	spawns := []Vec3{}
	foundation := false
	// Actual capsule collision, not only a point/AABB overlap test.
	walk := func(start, delta Vec3, steps int) Vec3 {
		p := start
		for i := 0; i < steps; i++ {
			r := field.Move(p, Vec3{delta[0], -.01, delta[2]})
			p = r.Position
			if p[1] < .99 || p[1] > 1.01 {
				t.Fatalf("unsupported route at %v", p)
			}
		}
		return p
	}
	for _, object := range world.Objects {
		if object.ModelPath != "" {
			t.Fatalf("unexpected asset dependency: %s", object.Name)
		}
		if object.Name == "Foundation" {
			foundation = object.Scale == (Vec3{620, 1, 520})
		}
		if object.Type != PlayerSpawnObject {
			continue
		}
		p := object.Position
		for _, previous := range spawns {
			dx, dz := p[0]-previous[0], p[2]-previous[2]
			if dx*dx+dz*dz < 400 {
				t.Fatal("spawn spacing under 20 m")
			}
		}
		spawns = append(spawns, p)
		for _, step := range []float64{protocol.PositionStepOwn, protocol.PositionStepPublic} {
			quantized, err := protocol.QuantizePosition(p, step)
			if err != nil {
				t.Fatal(err)
			}
			for axis := range p {
				if math.Abs(protocol.Dequantize(quantized[axis], step)-float64(p[axis])) > step/2+.0001 {
					t.Fatalf("large-map position clipped: %v", p)
				}
			}
		}
		settled := field.Move(p, Vec3{0, -.05, 0})
		if !settled.Grounded || math.Abs(float64(settled.Position[0]-p[0])) > .001 || math.Abs(float64(settled.Position[2]-p[2])) > .001 {
			t.Fatalf("spawn intersects geometry or lacks support: %s %v", object.Name, settled)
		}
		// Both exits around each shield must lead onto its connected street.
		for _, direction := range []float32{-1, 1} {
			end := walk(p, Vec3{0, 0, .25 * direction}, 40)
			if math.Abs(float64(end[2]-p[2]-10*direction)) > .02 {
				t.Fatalf("blocked spawn exit: %s", object.Name)
			}
		}
	}
	if !foundation || len(spawns) != 100 {
		t.Fatalf("foundation=%v spawns=%d", foundation, len(spawns))
	}
	// Traverse every continuous north/south and east/west street end to end.
	for x := -240; x <= 240; x += 60 {
		end := walk(Vec3{float32(x), 1.00003, -250}, Vec3{0, 0, .5}, 1000)
		if end[2] < 249.9 {
			t.Fatalf("blocked street x=%d: %v", x, end)
		}
	}
	for z := -200; z <= 200; z += 50 {
		end := walk(Vec3{-300, 1.00003, float32(z)}, Vec3{.5, 0, 0}, 1200)
		if end[0] < 299.9 {
			t.Fatalf("blocked street z=%d: %v", z, end)
		}
	}
	for _, route := range []struct {
		start, delta Vec3
		axis         int
		limit        float32
	}{
		{Vec3{-300, 1.00003, 0}, Vec3{-.5, 0, 0}, 0, -307.5},
		{Vec3{300, 1.00003, 0}, Vec3{.5, 0, 0}, 0, 307.5},
		{Vec3{0, 1.00003, -250}, Vec3{0, 0, -.5}, 2, -257.5},
		{Vec3{0, 1.00003, 250}, Vec3{0, 0, .5}, 2, 257.5},
	} {
		end := walk(route.start, route.delta, 40)
		if math.Abs(float64(end[route.axis]-route.limit)) > .2 {
			t.Fatalf("boundary escape: %v", end)
		}
	}
	for _, o := range world.Objects {
		if strings.HasPrefix(o.Name, "Boundary") && o.Collision && o.Scale[1] < 6 {
			t.Fatal("boundary too low")
		}
	}
}
