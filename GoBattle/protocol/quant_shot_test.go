// 量子化された射撃軌跡の符号化と復号を検証するテスト。

package protocol

import (
	"encoding/binary"
	"math"
	"math/rand"
	"testing"
)

func TestQuantizedTraceRoundingAtLegalRange(t *testing.T) {
	trace := Trace{ShotID: 1, ShooterID: 2, Origin: [3]float32{0.00499, 0.00499, 0}, Endpoint: [3]float32{213.42501, 210.85501, 0}}
	payload, err := EncodeQuantizedTrace(trace, 0, 1)
	if err != nil {
		t.Fatal(err)
	}
	if _, err = DecodeQuantizedTrace(payload); err != nil {
		t.Fatal("legal rounded shot rejected", err)
	}
	if _, _, err = EncodeCombatEvents(1, []CombatEvent{{Type: QuantizedShotTrace, Payload: payload}}); err != nil {
		t.Fatal("legal event stops queue", err)
	}
}

func TestQuantizedTraceRoundtripAndSize(t *testing.T) {
	cases := []struct {
		name             string
		origin, endpoint [3]float32
		generation, tick uint32
	}{
		{"typical", [3]float32{1.25, 1.7, -2.4}, [3]float32{121.25, 1.7, -2.4}, 1, 600},
		{"flat500 negative", [3]float32{-250, 1.7, -250}, [3]float32{20, 2, -190}, 1, 1800},
		{"positive quantization limit", [3]float32{21474800, 0, 0}, [3]float32{21475000, 0, 0}, math.MaxUint32, math.MaxUint32},
		{"negative quantization limit", [3]float32{-21474800, 0, 0}, [3]float32{-21475000, 0, 0}, math.MaxUint32, 0},
		{"all axes large", [3]float32{-20000000, 20000000, -20000000}, [3]float32{-19999850, 20000150, -20000150}, math.MaxUint32, math.MaxUint32},
	}
	for _, test := range cases {
		t.Run(test.name, func(t *testing.T) {
			for kind := byte(0); kind <= 2; kind++ {
				trace := Trace{ShotID: math.MaxUint32, ShooterID: 999999, Tick: test.tick, Origin: test.origin, Endpoint: test.endpoint, Kind: kind}
				encoded, err := EncodeQuantizedTrace(trace, 127, test.generation)
				if err != nil {
					t.Fatal(err)
				}
				decoded, err := DecodeQuantizedTrace(encoded)
				if err != nil {
					t.Fatalf("encoded trace rejected: %v (%x)", err, encoded)
				}
				origin, _ := QuantizePosition(trace.Origin, PositionStepPublic)
				endpoint, _ := QuantizePosition(trace.Endpoint, PositionStepPublic)
				want := QuantizedTrace{Slot: 127, Generation: test.generation, ShotID: trace.ShotID, Tick: trace.Tick, Origin: origin, Endpoint: endpoint, Kind: kind}
				if decoded != want {
					t.Fatalf("trace roundtrip: %+v != %+v", decoded, want)
				}
				if kind == 0 {
					t.Logf("legacy=37 B quantized=%d B change=%.1f%%", len(encoded), float64(len(encoded)-37)*100/37)
				}
			}
		})
	}
}

func TestQuantizedTraceRandomDirectionsAndTickWrap(t *testing.T) {
	random := rand.New(rand.NewSource(2801))
	for index := 0; index < 2000; index++ {
		trace := Trace{ShotID: uint32(index) + 1, ShooterID: 2, Tick: math.MaxUint32 - 5 + uint32(index), Kind: byte(index % 3)}
		angle := random.Float64() * 2 * math.Pi
		elevation := random.Float64()*math.Pi - math.Pi/2
		distance := random.Float64() * 300
		for axis := range trace.Origin {
			trace.Origin[axis] = float32(random.Float64()*500 - 250)
		}
		trace.Endpoint = [3]float32{
			trace.Origin[0] + float32(distance*math.Cos(angle)*math.Cos(elevation)),
			trace.Origin[1] + float32(distance*math.Sin(elevation)),
			trace.Origin[2] + float32(distance*math.Sin(angle)*math.Cos(elevation)),
		}
		encoded, err := EncodeQuantizedTrace(trace, byte(index%128), uint32(index)+1)
		if err != nil {
			t.Fatal(err)
		}
		decoded, err := DecodeQuantizedTrace(encoded)
		if err != nil {
			t.Fatal(err)
		}
		origin, _ := QuantizePosition(trace.Origin, PositionStepPublic)
		endpoint, _ := QuantizePosition(trace.Endpoint, PositionStepPublic)
		if decoded.Origin != origin || decoded.Endpoint != endpoint || decoded.Tick != trace.Tick || decoded.Kind != trace.Kind {
			t.Fatalf("trace %d does not match quantized authority", index)
		}
	}
}

func TestQuantizedTraceRejectsMalformed(t *testing.T) {
	trace := Trace{ShotID: 1, ShooterID: 2, Tick: math.MaxUint32, Endpoint: [3]float32{300, 0, 0}}
	encoded, err := EncodeQuantizedTrace(trace, 0, 1)
	if err != nil {
		t.Fatal(err)
	}
	for length := 0; length < len(encoded); length++ {
		if _, err := DecodeQuantizedTrace(encoded[:length]); err == nil {
			t.Fatalf("truncated trace accepted at %d", length)
		}
	}
	if _, err := DecodeQuantizedTrace(append(append([]byte(nil), encoded...), 0)); err == nil {
		t.Fatal("trailing trace bytes accepted")
	}
	// generation=1 の1Bを非正規2B表現へ置き換える。
	noncanonical := append([]byte{encoded[0], 0x81, 0}, encoded[2:]...)
	if _, err := DecodeQuantizedTrace(noncanonical); err == nil {
		t.Fatal("noncanonical generation accepted")
	}
	// generation/ShotID の後に来る tick+kind の33bit上限を越える。
	badTick := binary.AppendUvarint(append([]byte(nil), encoded[:6]...), 1<<33)
	_, count := binary.Uvarint(encoded[6:])
	badTick = append(badTick, encoded[6+count:]...)
	if _, err := DecodeQuantizedTrace(badTick); err == nil {
		t.Fatal("overflow tick key accepted")
	}
	for _, bad := range []Trace{
		{ShotID: 0, ShooterID: 2},
		{ShotID: 1, ShooterID: 0},
		{ShotID: 1, ShooterID: 2, Kind: 3},
		{ShotID: 1, ShooterID: 2, Endpoint: [3]float32{301, 0, 0}},
		{ShotID: 1, ShooterID: 2, Origin: [3]float32{float32(math.NaN()), 0, 0}},
		{ShotID: 1, ShooterID: 2, Endpoint: [3]float32{0, float32(math.Inf(1)), 0}},
	} {
		if _, err := EncodeQuantizedTrace(bad, 0, 1); err == nil {
			t.Fatalf("invalid trace encoded: %+v", bad)
		}
	}
	if _, err := EncodeQuantizedTrace(trace, 128, 1); err == nil {
		t.Fatal("invalid slot accepted")
	}
	if _, err := EncodeQuantizedTrace(trace, 0, 0); err == nil {
		t.Fatal("zero generation accepted")
	}
	random := rand.New(rand.NewSource(2802))
	for index := 0; index < 500; index++ {
		data := make([]byte, random.Intn(100))
		random.Read(data)
		DecodeQuantizedTrace(data)
	}
}
