// 制御接続の切断時の処理を検証するテスト。

package server

import (
	"encoding/hex"
	"io"
	"os"
	"testing"
	"time"

	"hkframework/battle/protocol"
)

func TestControlDisconnectBeforeRemoval(t *testing.T) {
	for _, test := range []struct {
		command string
		reason  byte
	}{{"lobby-revoke person-1", 5}, {"lobby-reset", 2}} {
		t.Run(test.command, func(t *testing.T) {
			battle, client, address := testServer(t)
			battle.EnableLobby(nil, io.Discard)
			data, err := os.ReadFile("../protocol/testdata/join.bin")
			if err != nil {
				t.Fatal(err)
			}
			join, err := protocol.DecodeJoin(data)
			if err != nil {
				t.Fatal(err)
			}
			battle.handleControl("lobby-prepare match-1 1 2 60000 30000 15000")
			battle.handleControl("lobby-admit person-1 " + hex.EncodeToString(join.UserID[:]) + " 1")
			now := time.Now()
			if err = battle.handshake(address, data, now); err != nil {
				t.Fatal(err)
			}
			answerAdmissionProbes(t, battle, client, address, now, [3]time.Duration{})
			readPacket(t, client)
			readPacket(t, client)
			if !battle.handleControl(test.command) {
				t.Fatal("control rejected")
			}
			packet := readPacket(t, client)
			if packet.Type != protocol.Disconnect {
				t.Fatalf("wrong disconnect: %+v", packet)
			}
			if len(packet.Payload) != 1 {
				t.Fatal("disconnect reason must be one byte")
			}
			if packet.Payload[0] != test.reason {
				t.Fatalf("wrong disconnect reason: %d", packet.Payload[0])
			}
			if len(battle.sessions) != 0 {
				t.Fatal("session retained")
			}
		})
	}
}
