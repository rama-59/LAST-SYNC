// 座標や角度の量子化と可変長整数の処理を検証するテスト。

package protocol

import (
	"encoding/binary"
	"math"
	"math/rand"
	"testing"
)

func TestQuantizePositionHalfStepAndClamp(t *testing.T) {
	random := rand.New(rand.NewSource(28))
	for _, step := range []float64{PositionStepPublic, PositionStepOwn} {
		for index := 0; index < 5000; index++ {
			value := (random.Float64()*2 - 1) * 500
			quantized, err := Quantize(value, step, math.MinInt32, math.MaxInt32)
			if err != nil {
				t.Fatal(err)
			}
			if errorSize := math.Abs(Dequantize(quantized, step) - value); errorSize > step/2+1e-12 {
				t.Fatalf("step=%g value=%g error=%g", step, value, errorSize)
			}
		}
		for _, value := range []float64{-0.5 * step, 0.5 * step, -1.5 * step, 1.5 * step, 0, float64(math.MinInt32) * step, float64(math.MaxInt32) * step} {
			quantized, err := Quantize(value, step, math.MinInt32, math.MaxInt32)
			if err != nil {
				t.Fatal(err)
			}
			if quantized != int32(math.Round(value/step)) {
				t.Fatalf("rounding mismatch: %g -> %d", value, quantized)
			}
		}
	}
	for _, test := range []struct {
		value float64
		want  int32
	}{{math.MaxFloat64, 100}, {-math.MaxFloat64, -100}, {1.005, 100}, {-1.005, -100}} {
		got, err := Quantize(test.value, 0.01, -100, 100)
		if err != nil {
			t.Fatal(err)
		}
		if got != test.want {
			t.Fatalf("finite clamp %g: got %d want %d", test.value, got, test.want)
		}
	}
	position := [3]float32{-250.1234, 1.05, 249.9999}
	for _, step := range []float64{PositionStepOwn, PositionStepPublic} {
		quantized, err := QuantizePosition(position, step)
		if err != nil {
			t.Fatal(err)
		}
		for axis, value := range position {
			if math.Abs(Dequantize(quantized[axis], step)-float64(value)) > step/2+1e-12 {
				t.Fatal("vector position exceeds half-step error")
			}
		}
	}
}

func TestQuantizeRejectsNonFiniteAndInvalidStep(t *testing.T) {
	for _, value := range []float64{math.NaN(), math.Inf(1), math.Inf(-1)} {
		if _, err := Quantize(value, 0.01, -100, 100); err == nil {
			t.Fatal("non-finite scalar accepted")
		}
		if _, err := QuantizePosition([3]float32{0, float32(value), 0}, PositionStepPublic); err == nil {
			t.Fatal("non-finite position accepted")
		}
		if _, _, err := QuantizeAngles(float32(value), 0); err == nil {
			t.Fatal("non-finite yaw accepted")
		}
		if _, _, err := QuantizeAngles(0, float32(value)); err == nil {
			t.Fatal("non-finite pitch accepted")
		}
		if _, err := QuantizeVertical(float32(value)); err == nil {
			t.Fatal("non-finite velocity accepted")
		}
	}
	for _, step := range []float64{0, -1, math.NaN(), math.Inf(1)} {
		if _, err := Quantize(1, step, -100, 100); err == nil {
			t.Fatal("invalid step accepted")
		}
	}
	if _, err := Quantize(1, 0.01, 1, -1); err == nil {
		t.Fatal("reversed clamp bounds accepted")
	}
}

func TestZigzagAndCanonicalVarint(t *testing.T) {
	values := []int32{math.MinInt32, math.MaxInt32, -16384, -128, -1, 0, 1, 127, 16384}
	for _, value := range values {
		if Unzigzag(Zigzag(value)) != value {
			t.Fatalf("zigzag roundtrip failed for %d", value)
		}
		encoded := AppendSigned(nil, value)
		reader := quantReader{data: encoded}
		if reader.signed() != value {
			t.Fatalf("signed varint roundtrip failed for %d", value)
		}
		if !reader.done() {
			t.Fatal("canonical varint was not consumed")
		}
		for length := 0; length < len(encoded); length++ {
			truncated := quantReader{data: encoded[:length]}
			truncated.signed()
			if truncated.err == nil {
				t.Fatalf("truncated varint accepted: %x", encoded[:length])
			}
		}
	}
	for _, encoded := range [][]byte{{0x80, 0}, {0x81, 0}, {0xff, 0xff, 0xff, 0xff, 0x1f}, binary.AppendUvarint(nil, math.MaxUint64)} {
		reader := quantReader{data: encoded}
		reader.varint()
		if reader.err == nil {
			t.Fatalf("noncanonical/overflow varint accepted: %x", encoded)
		}
	}
}

func TestQuantizeAnglesVerticalAndSequenceWrap(t *testing.T) {
	yawStep := 360 / float64(1<<YawBits)
	pitchStep := 180 / float64((1<<PitchBits)-1)
	for yaw := -1080.0; yaw <= 1080; yaw += 0.37 {
		q, _, err := QuantizeAngles(float32(yaw), 0)
		if err != nil {
			t.Fatal(err)
		}
		if math.Abs(math.Remainder(float64(q)*yawStep-float64(float32(yaw)), 360)) > yawStep/2+1e-7 {
			t.Fatalf("yaw half-step failure: %g -> %d", yaw, q)
		}
	}
	for _, pitch := range []float32{-1000, -90, -89.8, -0.001, 0, 0.001, 89.8, 90, 1000} {
		_, q, err := QuantizeAngles(360, pitch)
		if err != nil {
			t.Fatal(err)
		}
		want := math.Max(-90, math.Min(90, float64(pitch)))
		if math.Abs(float64(q)*pitchStep-90-want) > pitchStep/2+1e-12 {
			t.Fatalf("pitch half-step failure: %g -> %d", pitch, q)
		}
	}
	verticalStep := (VerticalMax - VerticalMin) / float64((1<<VerticalBits)-1)
	for value := float32(-60); value <= 16; value += 0.03125 {
		q, err := QuantizeVertical(value)
		if err != nil {
			t.Fatal(err)
		}
		want := math.Max(VerticalMin, math.Min(VerticalMax, float64(value)))
		if math.Abs(DequantizeVertical(q)-want) > verticalStep/2+1e-12 {
			t.Fatalf("vertical half-step failure: %g -> %d", value, q)
		}
	}
	for _, test := range []struct {
		a, b uint16
		want bool
	}{{0, 65535, true}, {1, 65534, true}, {65535, 0, false}, {7, 7, false}, {32768, 0, false}, {0, 32768, false}, {32767, 0, true}} {
		if got := Sequence16After(test.a, test.b); got != test.want {
			t.Fatalf("sequence %d after %d = %t", test.a, test.b, got)
		}
	}
}
