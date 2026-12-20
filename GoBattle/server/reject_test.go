// 対応しないプロトコルバージョンへの拒否応答を検証するテスト。

package server

import (
	"encoding/binary"
	"hkframework/battle/protocol"
	"net"
	"testing"
	"time"
)

func TestVersionRejectBounds(t *testing.T) {
	battle, client, address := testServer(t)
	now := time.Now()
	payload := make([]byte, 11)
	binary.BigEndian.PutUint16(payload, protocol.ProtocolVersion-1)
	for i := 0; i < 2; i++ {
		if err := battle.handshake(address, payload, now); err != nil {
			t.Fatal(err)
		}
		packet := readPacket(t, client)
		if packet.Type != protocol.Reject || len(packet.Payload) != 11 {
			t.Fatal("reject shape")
		}
		if packet.Payload[0] != 1 || binary.BigEndian.Uint16(packet.Payload[1:]) != protocol.ProtocolVersion {
			t.Fatal("reject reason/version")
		}
		if binary.BigEndian.Uint64(packet.Payload[3:]) != battle.fingerprint {
			t.Fatal("fingerprint")
		}
	}
	battle.handshake(address, payload, now)
	client.SetReadDeadline(time.Now().Add(20 * time.Millisecond))
	buffer := make([]byte, 100)
	if _, _, err := client.ReadFromUDP(buffer); err == nil {
		t.Fatal("rate limit bypass")
	}
	if len(battle.sessions) != 0 {
		t.Fatal("reject created session")
	}
	battle.handshake(address, payload, now.Add(time.Second))
	readPacket(t, client)
	battle.handshake(address, payload[:10], now.Add(2*time.Second))
	client.SetReadDeadline(time.Now().Add(20 * time.Millisecond))
	if _, _, err := client.ReadFromUDP(buffer); err == nil {
		t.Fatal("amplifying short request")
	}
	for i := 0; i < 1100; i++ {
		addr := &net.UDPAddr{IP: net.IPv4(127, 1, byte(i>>8), byte(i)), Port: address.Port}
		battle.rejectVersion(addr, payload, now.Add(3*time.Second))
	}
	if len(battle.rejectWindows) > 1024 {
		t.Fatal("unbounded source state")
	}
}
