// ダメージと撃破通知のパケット生成を検証するテスト。

package protocol

import (
	"bytes"
	"testing"
)

func TestCPPCombatFixtures(t *testing.T) {
	damage, err := EncodeDamage(42, 2, 3, [3]float32{1, 2, 3}, 10)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(damage, fixture(t, "damage.bin")) {
		t.Fatal("C++ damage bytes differ")
	}
	kill, err := EncodeKill(42, 2, 3)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(kill, fixture(t, "kill.bin")) {
		t.Fatal("C++ kill bytes differ")
	}
	packet, err := EncodePacket(Packet{Type: PlayerKilled, Payload: kill})
	if err != nil {
		t.Fatal("kill omitted from whitelist", err)
	}
	if _, err = DecodePacket(packet); err != nil {
		t.Fatal(err)
	}
}
