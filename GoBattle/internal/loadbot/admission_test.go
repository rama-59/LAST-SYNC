package loadbot

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"net"
	"sync/atomic"
	"testing"
	"time"

	"hkframework/battle/protocol"
)

func TestAdmissionTicketAndName(t *testing.T) {
	a := &Admission{Name: "lobbybot-0003", Ticket: [16]byte{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}}
	payload, err := admissionPayload(3, a)
	if err != nil {
		t.Fatal(err)
	}
	join, err := protocol.DecodeJoin(payload)
	if err != nil || join.Version != protocol.ProtocolVersion || join.UserID != a.Ticket || join.Name != a.Name || join.Nonce != 4 {
		t.Fatal("lobby credential changed", err)
	}
	if _, err := admissionPayload(0, &Admission{Name: "bad", Ticket: [16]byte{}}); err == nil {
		t.Fatal("zero ticket accepted")
	}
	if _, err := admissionPayload(0, &Admission{Name: "bad\n", Ticket: a.Ticket}); err == nil {
		t.Fatal("invalid name accepted")
	}
}
func TestAdmissionReportsOnlyValidatedHandshakeAndDisconnects(t *testing.T) {
	udp, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer udp.Close()
	a := &Admission{Address: udp.LocalAddr().String(), Name: "lobbybot-0000", Ticket: [16]byte{1, 2, 3}}
	var joined, closed atomic.Int32
	a.Joined = func(context.Context) error { joined.Add(1); return nil }
	a.Close = func() { closed.Add(1) }
	done := make(chan struct{})
	captured := make(chan protocol.Join, 1)
	disconnected := make(chan struct{}, 1)
	go func() {
		defer close(done)
		_ = udp.SetReadDeadline(time.Now().Add(2 * time.Second))
		buffer := make([]byte, 65536)
		n, addr, err := udp.ReadFromUDP(buffer)
		if err != nil {
			return
		}
		packet, err := protocol.DecodePacket(buffer[:n])
		if err != nil {
			return
		}
		join, err := protocol.DecodeJoin(packet.Payload)
		if err != nil {
			return
		}
		captured <- join
		send := func(payload []byte) {
			data, _ := protocol.EncodePacket(protocol.Packet{Type: protocol.HandshakeAck, Payload: payload})
			_, _ = udp.WriteToUDP(data, addr)
		}
		send([]byte{0}) // Must not report success for malformed ACK.
		time.Sleep(20 * time.Millisecond)
		if joined.Load() != 0 {
			t.Error("premature success report")
		}
		base, _ := protocol.EncodeJoinAck(protocol.JoinAck{ClientID: 2, Name: a.Name, ServerTick: 10})
		ack, _ := protocol.AppendDeltaJoinAck(base, 123)
		send(ack)
		send(ack)
		for {
			n, _, err = udp.ReadFromUDP(buffer)
			if err != nil {
				return
			}
			packet, err = protocol.DecodePacket(buffer[:n])
			if err == nil && packet.Type == protocol.Disconnect {
				disconnected <- struct{}{}
				return
			}
		}
	}()
	config := Config{Bots: 1, Duration: 80 * time.Millisecond, PreparationTimeout: time.Second, Acquire: func(context.Context, int) (*Admission, error) { time.Sleep(100 * time.Millisecond); return a, nil }}
	start := time.Now()
	result, err := Run(context.Background(), config)
	if err != nil {
		t.Fatal(err)
	}
	if result.Joined != 1 || !result.Bots[0].Transferred || result.Bots[0].Error != "" || joined.Load() != 1 || closed.Load() != 1 || time.Since(start) < 180*time.Millisecond || result.MeasuredSeconds < 0.07 || result.MeasuredSeconds > 0.15 {
		t.Fatalf("admission lifecycle %+v joined=%d closed=%d", result, joined.Load(), closed.Load())
	}
	select {
	case join := <-captured:
		if join.UserID != a.Ticket || join.Name != a.Name {
			t.Fatal("credential not injected")
		}
	case <-time.After(time.Second):
		t.Fatal("handshake absent")
	}
	select {
	case <-disconnected:
	case <-time.After(time.Second):
		t.Fatal("disconnect absent")
	}
	<-done
	jsonBytes, err := json.Marshal(result)
	if err != nil || bytes.Contains(jsonBytes, []byte("010203")) || bytes.Contains(jsonBytes, []byte("Ticket")) {
		t.Fatal("result contains credential")
	}
}
func TestAdmissionTimeoutCleansUp(t *testing.T) {
	udp, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer udp.Close()
	var closed atomic.Int32
	result, err := Run(context.Background(), Config{Bots: 1, Duration: time.Second, PreparationTimeout: 30 * time.Millisecond, Acquire: func(context.Context, int) (*Admission, error) {
		return &Admission{Address: udp.LocalAddr().String(), Name: "bot", Ticket: [16]byte{1}, Joined: func(context.Context) error { t.Error("reported without ACK"); return nil }, Close: func() { closed.Add(1) }}, nil
	}})
	if err != nil || closed.Load() != 1 || result.Joined != 0 || result.Bots[0].Error == "" {
		t.Fatalf("timeout cleanup %+v %v", result, err)
	}
}

func TestInvalidAdmissionReleasesReservation(t *testing.T) {
	var closed atomic.Int32
	result, err := Run(context.Background(), Config{Bots: 1, Duration: time.Second, PreparationTimeout: time.Second, Acquire: func(context.Context, int) (*Admission, error) {
		return &Admission{Close: func() { closed.Add(1) }}, nil
	}})
	if err != nil || closed.Load() != 1 || result.Bots[0].Error == "" {
		t.Fatal("invalid admission reservation leaked")
	}
}
func TestFailedTransferIsNotReportedAsTransferred(t *testing.T) {
	udp, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer udp.Close()
	done := make(chan struct{})
	go func() {
		defer close(done)
		buffer := make([]byte, 1500)
		_ = udp.SetReadDeadline(time.Now().Add(time.Second))
		_, addr, err := udp.ReadFromUDP(buffer)
		if err != nil {
			return
		}
		base, _ := protocol.EncodeJoinAck(protocol.JoinAck{ClientID: 2, Name: "bot", ServerTick: 1})
		ack, _ := protocol.AppendDeltaJoinAck(base, 1)
		data, _ := protocol.EncodePacket(protocol.Packet{Type: protocol.HandshakeAck, Payload: ack})
		_, _ = udp.WriteToUDP(data, addr)
	}()
	var closed atomic.Int32
	result, err := Run(context.Background(), Config{Bots: 1, Duration: time.Second, PreparationTimeout: time.Second, Acquire: func(context.Context, int) (*Admission, error) {
		return &Admission{Address: udp.LocalAddr().String(), Name: "bot", Ticket: [16]byte{1}, Joined: func(context.Context) error { return errors.New("transfer rejected") }, Close: func() { closed.Add(1) }}, nil
	}})
	<-done
	if err != nil || !result.Bots[0].Joined || result.Bots[0].Transferred || result.Bots[0].Error == "" || closed.Load() != 1 || result.MeasuredSeconds != 0 {
		t.Fatal("failed transfer was counted as complete", err, result)
	}
}
