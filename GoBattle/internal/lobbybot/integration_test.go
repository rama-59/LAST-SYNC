package lobbybot

import (
	"context"
	"encoding/hex"
	"fmt"
	"net"
	"strings"
	"sync"
	"testing"
	"time"

	"hkframework/battle/internal/loadbot"
	"hkframework/battle/server"
	"hkframework/battle/simulation"
)

type controlEvents struct{ lines chan string }

func (w controlEvents) Write(data []byte) (int, error) {
	for _, line := range strings.Split(strings.TrimSpace(string(data)), "\n") {
		select {
		case w.lines <- line:
		default:
		}
	}
	return len(data), nil
}

// This test uses real managed GoBattle UDP admission, simulation, snapshots and
// disconnects, with a scripted TCP lobby. The separately documented smoke test
// also exercises the real hklobby process and its LocalProvider.
func TestTwoBotsManagedUDPAndCleanup(t *testing.T) {
	world, err := simulation.LoadMap("../../server/testdata/Combat.hkmap")
	if err != nil {
		t.Fatal(err)
	}
	battle, err := server.New(world, simulation.DefaultBody(), 2, 0, server.DefaultSettings())
	if err != nil {
		t.Fatal(err)
	}
	udp, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer udp.Close()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	commands := make(chan string)
	events := controlEvents{lines: make(chan string, 64)}
	battle.EnableLobby(commands, events)
	battleDone := make(chan error, 1)
	go func() { battleDone <- battle.Run(ctx, udp) }()
	waitEvent := func(prefix string) {
		t.Helper()
		select {
		case line := <-events.lines:
			if !strings.HasPrefix(line, prefix) {
				t.Fatal("unexpected worker control event", line)
			}
		case <-time.After(time.Second):
			t.Fatal("missing worker control event")
		}
	}
	commands <- "lobby-prepare match-1 2 2 60000 0 10"
	waitEvent("HKLOBBY READY")
	tickets := [][16]byte{{1, 2, 3, 4}, {5, 6, 7, 8}}
	for i, ticket := range tickets {
		commands <- fmt.Sprintf("lobby-admit %d %s 1", i+1, hex.EncodeToString(ticket[:]))
		waitEvent("HKLOBBY ADMIT")
	}
	listener, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	var scripts sync.WaitGroup
	listenerDone := make(chan struct{})
	go func() {
		defer close(listenerDone)
		for i := 0; i < 2; i++ {
			conn, err := listener.Accept()
			if err != nil {
				return
			}
			scripts.Add(1)
			go func(index int, c net.Conn) {
				defer scripts.Done()
				defer c.Close()
				_ = c.SetDeadline(time.Now().Add(3 * time.Second))
				join := receive(t, c)
				d := decoder{data: join.payload}
				name := d.text()
				if !d.done() {
					t.Error("bad JOIN name")
				}
				transmit(t, c, snapshotFrame(join.request, name, "idle"))
				ready := receive(t, c)
				host, port, _ := net.SplitHostPort(udp.LocalAddr().String())
				state := fmt.Sprintf("assigned %s %s %s match-1", host, port, hex.EncodeToString(tickets[index][:]))
				transmit(t, c, frame{opMatch, 0, wireString(state)})
				transmit(t, c, readyFrame(ready.request, "preparing"))
				transfer := receive(t, c)
				if transfer.opcode != opSucceeded {
					t.Error("missing transfer success report")
					return
				}
				transmit(t, c, snapshotFrame(transfer.request, name, strings.Replace(state, "assigned", "playing", 1)))
				if _, err := readFrame(c); err == nil {
					t.Error("successful transfer sent LEAVE")
				}
			}(i, conn)
		}
	}()
	cfg := Config{Config: loadbot.Config{Bots: 2, Duration: 350 * time.Millisecond, PreparationTimeout: 2 * time.Second, Seed: 7}, LobbyURL: "tcp://" + listener.Addr().String(), LobbyConcurrency: 2, NamePrefix: "integration-bot"}
	result, err := Run(context.Background(), cfg)
	if err != nil {
		t.Fatal(err)
	}
	if result.Joined != 2 {
		t.Fatalf("two managed clients not admitted: %+v", result)
	}
	ids := map[uint32]bool{}
	for _, bot := range result.Bots {
		if !bot.Transferred || bot.Error != "" || bot.Snapshots == 0 || bot.Commands == 0 || bot.LastProcessed == 0 || bot.InvalidPackets != 0 {
			t.Fatalf("managed UDP path incomplete: %+v", bot)
		}
		if ids[bot.ClientID] {
			t.Fatal("identity collision")
		}
		ids[bot.ClientID] = true
	}
	joined, left := 0, 0
	deadline := time.After(time.Second)
	for left < 2 {
		select {
		case line := <-events.lines:
			if strings.HasPrefix(line, "HKLOBBY JOIN") {
				joined++
			}
			if strings.HasPrefix(line, "HKLOBBY LEFT") {
				left++
			}
		case <-deadline:
			t.Fatalf("disconnect cleanup not observed: joined=%d left=%d", joined, left)
		}
	}
	if joined != 2 {
		t.Fatal("worker did not prove both joins")
	}
	<-listenerDone
	scripts.Wait()
	cancel()
	if err := <-battleDone; err != nil {
		t.Fatal(err)
	}
}
