// C++ と共有する通信形式と不正入力への対応を検証するテスト。

package protocol

import (
	"bytes"
	"encoding/binary"
	"math"
	"os"
	"testing"
)

func fixture(t *testing.T, name string) []byte {
	t.Helper()
	data, err := os.ReadFile("testdata/" + name)
	if err != nil {
		t.Fatal(err)
	}
	return data
}

func TestCPPWireFixtures(t *testing.T) {
	commands, err := DecodeCommands(fixture(t, "input-batch.bin"), 2)
	if err != nil {
		t.Fatal(err)
	}
	expectedCommand := Command{2, 7, 10, [3]float32{.25, 0, -.5}, 90, 12, 2, 2.5, 1}
	if len(commands) != 1 {
		t.Fatal(len(commands))
	}
	if commands[0] != expectedCommand {
		t.Fatalf("input: %+v", commands)
	}
}

func TestMalformedPackets(t *testing.T) {
	good := fixture(t, "packet.bin")
	for size := 0; size < len(good); size++ {
		if _, err := DecodePacket(good[:size]); err == nil {
			t.Fatalf("accepted truncation %d", size)
		}
	}
	cases := [][]byte{append(append([]byte(nil), good...), 0), {255, 0, 0, 0, 0}, {17, 4, 177, 0, 0}}
	for _, data := range cases {
		if _, err := DecodePacket(data); err == nil {
			t.Fatal("accepted malformed frame")
		}
	}
	if _, err := EncodePacket(Packet{ShotTrace, 0, make([]byte, 1201)}); err == nil {
		t.Fatal("oversize accepted")
	}
	max, err := EncodePacket(Packet{WorldSnapshot, 0, make([]byte, 1200)})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := DecodePacket(max); err != nil {
		t.Fatal(err)
	}
}

func TestCommandIdentityAndValidation(t *testing.T) {
	good := fixture(t, "input-batch.bin")
	for _, id := range []uint32{0, 1, 3} {
		if _, err := DecodeCommands(good, id); err == nil {
			t.Fatal("spoofed identity accepted")
		}
	}
	for size := 0; size < len(good); size++ {
		if _, err := DecodeCommands(good[:size], 2); err == nil {
			t.Fatal("short input accepted")
		}
	}
	for _, offset := range []int{13, 17, 21, 25, 29} {
		bad := append([]byte(nil), good...)
		binary.BigEndian.PutUint32(bad[offset:], math.Float32bits(float32(math.NaN())))
		if _, err := DecodeCommands(bad, 2); err == nil {
			t.Fatal("non-finite input accepted")
		}
	}
	bad := append([]byte(nil), good...)
	bad[33] = ButtonCrouch | ButtonSprint
	if commands, err := DecodeCommands(bad, 2); err != nil || commands[0].Buttons != bad[33] {
		t.Fatal("movement buttons lost")
	}
	bad[33] = 64
	if _, err := DecodeCommands(bad, 2); err == nil {
		t.Fatal("unknown buttons accepted")
	}
	duplicated := append([]byte{2}, good[1:]...)
	duplicated = append(duplicated, good[1:]...)
	if _, err := DecodeCommands(duplicated, 2); err == nil {
		t.Fatal("duplicate sequence accepted")
	}
	if _, err := DecodeCommands(append(good, 0), 2); err == nil {
		t.Fatal("trailing bytes accepted")
	}
}

func FuzzDecoders(f *testing.F) {
	f.Add([]byte{1, 0, 0, 0, 0})
	f.Fuzz(func(t *testing.T, data []byte) {
		DecodePacket(data)
		DecodeCommands(data, 2)
		DecodeQuantizedTrace(data)
		DecodeJoin(data)
		DecodePing(data)
	})
}

func TestCPPConnectionFixtures(t *testing.T) {
	join, err := DecodeJoin(fixture(t, "join.bin"))
	if err != nil {
		t.Fatal(err)
	}
	if join.Version != ProtocolVersion {
		t.Fatal("protocol version mismatch")
	}
	if join.Name != "Player" {
		t.Fatal(join.Name)
	}
	if join.Nonce != 0x0102030405060708 {
		t.Fatal("nonce endian mismatch")
	}
	if !join.Guest {
		t.Fatal("guest flag mismatch")
	}
	for index, value := range join.UserID {
		if value != byte(index+1) {
			t.Fatal("ticket bytes changed")
		}
	}
	ack, err := EncodeJoinAck(JoinAck{2, 100, "Player", 0x1122334455667788})
	if err != nil {
		t.Fatal(err)
	}
	ack, err = AppendDeltaJoinAck(ack, 0x0102030405060708)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(ack, fixture(t, "join-ack.bin")) {
		t.Fatal("C++/Go ack bytes differ")
	}
	settings, err := EncodeSettings(NetworkSettings{1, 3, 100, 2.5})
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(settings, fixture(t, "settings.bin")) {
		t.Fatal("C++/Go settings bytes differ")
	}
	if !bytes.Equal(EncodePong(12345, 100), fixture(t, "pong.bin")) {
		t.Fatal("C++/Go pong bytes differ")
	}
}

func TestConnectionValidation(t *testing.T) {
	good := fixture(t, "join.bin")
	for size := 0; size < len(good); size++ {
		if _, err := DecodeJoin(good[:size]); err == nil {
			t.Fatal("truncated join accepted")
		}
	}
	for _, name := range []string{"", "a\n", "\xC0\x80", "\xC2\x80"} {
		if _, err := EncodeJoinAck(JoinAck{2, 1, name, 1}); err == nil {
			t.Fatal("invalid name accepted")
		}
	}
	if _, err := DecodeJoin(append(good, 0)); err == nil {
		t.Fatal("trailing data accepted")
	}
	bad := append([]byte(nil), good...)
	for index := 3 + int(bad[2]); index < 3+int(bad[2])+16; index++ {
		bad[index] = 0
	}
	if _, err := DecodeJoin(bad); err == nil {
		t.Fatal("zero ticket accepted")
	}
	bad = append([]byte(nil), good...)
	bad[3+int(bad[2])+16] = 2
	if _, err := DecodeJoin(bad); err == nil {
		t.Fatal("invalid guest accepted")
	}
	bad = append([]byte(nil), good...)
	binary.BigEndian.PutUint64(bad[len(bad)-8:], 0)
	if _, err := DecodeJoin(bad); err == nil {
		t.Fatal("zero nonce accepted")
	}
	if _, err := EncodeSettings(NetworkSettings{1, 0, 100, 2.5}); err == nil {
		t.Fatal("zero cadence")
	}
	if _, err := EncodeSettings(NetworkSettings{1, 3, 100, float32(math.NaN())}); err == nil {
		t.Fatal("NaN correction")
	}
}

// TestCrouchPoseWire は途中の高さだけを追加送信し、欠落や範囲外の値を拒否することを検証する。
func TestCrouchPoseWire(t *testing.T) {
	for step := byte(0); step <= CrouchTicks; step++ {
		for _, down := range []bool{false, true} {
			if (step == 0 && down) || (step == CrouchTicks && !down) {
				continue
			}
			state, err := QuantizePublic(PlayerState{CrouchStep: step, Crouching: down, Sprinting: !down})
			if err != nil {
				t.Fatal(err)
			}
			data := appendPose(nil, state, false)
			r := quantReader{data: data}
			out, teleport := readPose(&r, YawBits, PitchBits)
			if !r.done() || out != state || teleport {
				t.Fatal(step, down, out, state)
			}
			if step == 0 || step == CrouchTicks {
				if len(data) != 3 {
					t.Fatal(data)
				}
			} else if len(data) != 4 || data[3] != step {
				t.Fatal(data)
			}
		}
	}
	for _, data := range [][]byte{{128, 0, 0}, {128, 0, 0, 0}, {128, 0, 0, CrouchTicks}, {128, 0, 0, 255}} {
		r := quantReader{data: data}
		readPose(&r, YawBits, PitchBits)
		if r.done() {
			t.Fatal(data)
		}
	}
}
