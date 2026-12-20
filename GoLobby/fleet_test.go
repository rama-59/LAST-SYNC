package lobby

import (
	"context"
	"fmt"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"testing"
	"time"
)

func TestFleetJoinBurstCoalescesOnlyCounts(t *testing.T) {
	peer := tcpPeer{}
	now := time.Now()
	s := lobbySnapshotIdentity{state: "queued"}
	if !peer.shouldSendSnapshot(now, s) {
		t.Fatal("initial state delayed")
	}
	for s.players = 1; s.players <= 340; s.players++ {
		if peer.shouldSendSnapshot(now, s) {
			t.Fatal("count burst filled the outbound queue")
		}
	}
	s.players = 340
	now = now.Add(100 * time.Millisecond)
	if !peer.shouldSendSnapshot(now, s) || peer.shouldSendSnapshot(now, s) {
		t.Fatal("latest count not delivered once")
	}
	s.state = "assigned"
	if !peer.shouldSendSnapshot(now, s) {
		t.Fatal("assignment delayed")
	}
	s.detail = "connection lost"
	if !peer.shouldSendSnapshot(now, s) {
		t.Fatal("error delayed")
	}
}

func fleetTestNodes(t *testing.T, build func(int) Provider) []vmPoolNode {
	t.Helper()
	var nodes []vmPoolNode
	for i := 0; i < 8; i++ {
		vm, role, guest := "team-01", "tdm", "192.168.122.10"
		if i >= 5 {
			vm, role, guest = "royale-01", "br", "192.168.122.11"
		}
		cfg := VMConfig{VMID: vm, Role: role, GuestHost: guest, RoomID: fmt.Sprintf("%016x", i+1), PublicPort: 55002 + i}
		nodes = append(nodes, vmPoolNode{cfg: cfg, provider: build(i)})
	}
	return nodes
}

func TestFleetRoleReservationsAndLimits(t *testing.T) {
	nodes := fleetTestNodes(t, func(i int) Provider { return poolNode("", i) })
	cfg := make([]VMConfig, len(nodes))
	for i, n := range nodes {
		cfg[i] = n.cfg
	}
	if err := validateVMPool(cfg); err != nil {
		t.Fatal(err)
	}
	for _, change := range []func(*VMConfig){
		func(c *VMConfig) { c.Role = "br" }, func(c *VMConfig) { c.ManagePower = true }, func(c *VMConfig) { c.GuestHost = cfg[6].GuestHost },
		func(c *VMConfig) { c.PublicPort = cfg[6].PublicPort }, func(c *VMConfig) { c.InitialLimit = new(int) },
	} {
		bad := append([]VMConfig(nil), cfg...)
		change(&bad[1])
		if validateVMPool(bad) == nil {
			t.Fatal("invalid cross-slot configuration accepted")
		}
	}
	p := newVMPool(nodes)
	defer p.Close()
	path := filepath.Join(t.TempDir(), "limits.json")
	if err := p.OpenFleetLimits(path); err != nil {
		t.Fatal(err)
	}
	if err := p.SetFleetLimit("team-01", 2); err != nil {
		t.Fatal(err)
	}
	l := Lobby{provider: p, matches: map[string]*match{"pending-a": {mode: 4}, "pending-b": {mode: 1}}}
	if l.canReserveModeLocked(4) || !l.canReserveModeLocked(5) {
		t.Fatal("unstarted TDM reservations must leave BR capacity available")
	}
	ctx, cancel := context.WithTimeout(context.Background(), time.Second)
	defer cancel()
	a, err := p.Acquire(ctx, Spec{MatchID: "a", Mode: 4})
	if err != nil {
		t.Fatal(err)
	}
	b, err := p.Acquire(ctx, Spec{MatchID: "b", Mode: 1})
	if err != nil {
		t.Fatal(err)
	}
	if err := p.SetFleetLimit("team-01", 0); err != nil {
		t.Fatal(err)
	}
	if err := p.SetFleetLimit("team-01", 6); err == nil {
		t.Fatal("accepted more than 5 slots")
	}
	royale, err := p.Acquire(ctx, Spec{MatchID: "br", Mode: 5})
	if err != nil {
		t.Fatal(err)
	}
	if a.(*poolLease).index >= 5 || b.(*poolLease).index >= 5 || royale.(*poolLease).index < 5 {
		t.Fatal("role crossed guests")
	}
	for _, worker := range []Worker{a, b, royale} {
		if err := p.Release(ctx, worker); err != nil {
			t.Fatal(err)
		}
	}
	if h := p.FleetHistory(); len(h) != 3 || h[0].Ended.Before(h[0].Started) || h[2].Mode != 5 {
		t.Fatal("incomplete history")
	}
	restarted := newVMPool(fleetTestNodes(t, func(i int) Provider { return poolNode("", i) }))
	defer restarted.Close()
	if err := restarted.OpenFleetLimits(path); err != nil {
		t.Fatal(err)
	}
	if restarted.FleetSlots()[0].Limit != 0 || restarted.FleetSlots()[6].Limit != 3 {
		t.Fatal("lost limits on restart")
	}
}

func realFleetPool(t *testing.T) *VMPool {
	t.Helper()
	binary := os.Getenv("HK_LOBBY_TEST_BINARY")
	if binary == "" {
		t.Skip("set HK_LOBBY_TEST_BINARY to a built gobattle")
	}
	binary, err := filepath.Abs(binary)
	if err != nil {
		t.Fatal(err)
	}
	root, err := filepath.Abs("..")
	if err != nil {
		t.Fatal(err)
	}
	var probes []net.PacketConn
	defer func() {
		for _, c := range probes {
			c.Close()
		}
	}()
	nodes := fleetTestNodes(t, func(i int) Provider {
		c, err := net.ListenPacket("udp4", "127.0.0.1:0")
		if err != nil {
			t.Fatal(err)
		}
		probes = append(probes, c)
		port := c.LocalAddr().(*net.UDPAddr).Port
		args := []string{"-lobby-managed", "-br-full-interest", "-max-players=100", "-listen=127.0.0.1:{port}", "-map-catalog=" + filepath.Join(root, "Data", "Maps", "server-catalog.json")}
		p, err := NewLocalProvider(ProcessConfig{Executable: binary, Directory: root, Args: args, Host: "127.0.0.1", BasePort: port, Count: 1})
		if err != nil {
			t.Fatal(err)
		}
		return p
	})
	for _, c := range probes {
		c.Close()
	}
	probes = nil
	return newVMPool(nodes)
}

// Exercise actual processes and control streams independently of SSH and the relay.
func TestFleetSixRealWorkers(t *testing.T) {
	pool := realFleetPool(t)
	defer pool.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	var workers []*poolLease
	pids := map[int]bool{}
	for i, mode := range []byte{5, 4, 4, 1, 1, 1} {
		spec := Spec{MatchID: fmt.Sprintf("fleet-%d", i), MapID: mapForMode(mode), Mode: mode, Initial: capacityForMode(mode), Capacity: capacityForMode(mode), Wait: time.Minute}
		w, err := pool.Acquire(ctx, spec)
		if err != nil {
			t.Fatalf("start %s: %v", spec.MatchID, err)
		}
		lease := w.(*poolLease)
		if want := roleForMode(mode); pool.nodes[lease.index].cfg.Role != want {
			t.Fatalf("wrong guest for %s", want)
		}
		pid := lease.Worker.(*processWorker).cmd.Process.Pid
		if pids[pid] {
			t.Fatal("reused occupied process")
		}
		pids[pid] = true
		workers = append(workers, lease)
	}
	for _, w := range workers {
		if code, _, err := w.AdminForMatch(ctx, w.matchID, "GET", "/v1/state", nil); err != nil || code != 200 {
			t.Fatalf("missing simultaneous worker state: %d %v", code, err)
		}
	}
	if err := pool.Release(ctx, workers[1]); err != nil {
		t.Fatal(err)
	}
	for i, w := range workers {
		if i != 1 {
			if code, _, err := w.AdminForMatch(ctx, w.matchID, "GET", "/v1/state", nil); code != 200 || err != nil {
				t.Fatal("releasing sibling disrupted live worker")
			}
		}
	}
	t.Log("6 simultaneous worker processes acknowledged READY and returned match-scoped state: BR x1, 4v4 x2, 1v1 x3")
}

// Run the production measurement client against a real TCP lobby, match workers and UDP
// clients on one Linux host. Physical guest capacity must be measured on the target VMs.
func TestFleetMixedUDP(t *testing.T) {
	bot := os.Getenv("HK_LOBBY_BOT_BINARY")
	if bot == "" || runtime.GOOS != "linux" {
		t.Skip("Linux mixed-load test requires HK_LOBBY_TEST_BINARY and HK_LOBBY_BOT_BINARY")
	}
	pool := realFleetPool(t)
	cfg := DefaultConfig()
	cfg.MaxMatches = len(pool.nodes)
	cfg.Wait = 3 * time.Second
	cfg.Load = time.Second
	cfg.PrepareTimeout = 90 * time.Second
	l, err := New(cfg, pool)
	if err != nil {
		pool.Close()
		t.Fatal(err)
	}
	t.Cleanup(func() { l.Close() })
	token, err := secret(32)
	if err != nil {
		t.Fatal(err)
	}
	admin, err := l.StartAdmin("127.0.0.1:0", token)
	if err != nil {
		t.Fatal(err)
	}
	defer admin.Close()
	tmp := t.TempDir()
	key := filepath.Join(tmp, "admin-token")
	if err := os.WriteFile(key, []byte(token), 0600); err != nil {
		t.Fatal(err)
	}
	tcpCfg := DefaultTCPConfig()
	tcpCfg.MaxConnectionsPerIP = 400 // All bot connections originate from this isolated runner.
	address := StartTCPTest(t, l, tcpCfg)
	_, port, err := net.SplitHostPort(admin.Address())
	if err != nil {
		t.Fatal(err)
	}
	results := os.Getenv("HK_FLEET_RESULTS")
	if results == "" {
		results = filepath.Join(tmp, "measurement")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 4*time.Minute)
	defer cancel()
	cmd := exec.CommandContext(ctx, "python3", "../Tools/Ubuntu/MeasureBattleFleet.py", "--lobby", "tcp://"+address, "--admin-port", port, "--admin-token", key, "--bot", bot, "--maps", "../Data/Maps", "--results", results, "--seconds", "40", "--overlap-seconds", "10")
	if modes := os.Getenv("HK_FLEET_MODES"); modes != "" {
		cmd.Args = append(cmd.Args, "--modes", modes)
	}
	output, err := cmd.CombinedOutput()
	t.Logf("%s", output)
	if err != nil {
		t.Fatalf("mixed TCP/UDP load: %v", err)
	}
}
