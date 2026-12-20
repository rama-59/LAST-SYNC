package server

import (
	"bytes"
	"encoding/hex"
	"net"
	"os"
	"strings"
	"testing"
	"time"

	"hkframework/battle/protocol"
)

func answerAdmissionProbes(t *testing.T, battle *Server, client *net.UDPConn, address *net.UDPAddr, now time.Time, delays [3]time.Duration) {
	t.Helper()
	for _, delay := range delays {
		challenge := readPacket(t, client)
		if challenge.Type != protocol.Ping || len(challenge.Payload) != 8 {
			t.Fatalf("expected 8-byte admission ping, got type %d", challenge.Type)
		}
		now = now.Add(delay)
		if err := battle.receive(address, protocol.Packet{Type: protocol.Pong, Payload: challenge.Payload}, now); err != nil {
			t.Fatal(err)
		}
	}
}

func TestAdmissionRTTMedian(t *testing.T) {
	for _, trial := range []struct {
		name    string
		delays  [3]time.Duration
		allowed bool
	}{
		{"700ms", [3]time.Duration{700, 700, 700}, false},
		{"one spike", [3]time.Duration{30, 700, 30}, true},
		{"two slow", [3]time.Duration{501, 200, 501}, false},
		{"at limit", [3]time.Duration{500, 500, 500}, true},
	} {
		t.Run(trial.name, func(t *testing.T) {
			battle, client, address := testServer(t)
			var output bytes.Buffer
			battle.EnableLobby(nil, &output)
			data, err := os.ReadFile("../protocol/testdata/join.bin")
			if err != nil {
				t.Fatal(err)
			}
			join, err := protocol.DecodeJoin(data)
			if err != nil {
				t.Fatal(err)
			}
			battle.handleControl("lobby-prepare match-1 1 2 60000 30000 15000")
			battle.handleControl("lobby-admit person " + hex.EncodeToString(join.UserID[:]))
			now := time.Now()
			if err := battle.handshake(address, data, now); err != nil {
				t.Fatal(err)
			}
			if len(battle.players) != 0 {
				t.Fatal("player admitted before probes")
			}
			for i := range trial.delays {
				trial.delays[i] *= time.Millisecond
			}
			answerAdmissionProbes(t, battle, client, address, now, trial.delays)
			reply := readPacket(t, client)
			if trial.allowed {
				if reply.Type != protocol.HandshakeAck || len(battle.players) != 1 {
					t.Fatal("missing admission")
				}
			} else {
				if reply.Type != protocol.Reject || len(reply.Payload) != 11 || reply.Payload[0] != rejectHighLatency {
					t.Fatal("missing high RTT rejection")
				}
				if len(battle.players) != 0 || strings.Contains(output.String(), "HKLOBBY JOIN") {
					t.Fatal("rejection leaked a reservation into the game")
				}
			}
		})
	}
}
