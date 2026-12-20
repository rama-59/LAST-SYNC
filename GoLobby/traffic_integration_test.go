package lobby

import (
	"context"
	"net"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

// Real stdin/base64 admin pipe and UDP. No VM, SSH or external services.
func TestRealWorkerTrafficLargeReportResetReuseAndRestart(t *testing.T) {
	binary := os.Getenv("HK_LOBBY_TEST_BINARY")
	if binary == "" {
		t.Skip("set HK_LOBBY_TEST_BINARY")
	}
	binary, _ = filepath.Abs(binary)
	root, _ := filepath.Abs("..")
	probe, err := net.ListenPacket("udp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	port := probe.LocalAddr().(*net.UDPAddr).Port
	probe.Close()
	p, err := NewLocalProvider(ProcessConfig{Executable: binary, Args: []string{"--lobby-managed", "--port={port}", "--max-players=4"}, Directory: root, Host: "127.0.0.1", BasePort: port, Count: 1})
	if err != nil {
		t.Fatal(err)
	}
	cfg := DefaultConfig()
	cfg.Threshold = 1
	cfg.Capacity = 4
	cfg.AssignmentTimeout = time.Minute
	l, err := New(cfg, p)
	if err != nil {
		p.Close()
		t.Fatal(err)
	}
	defer l.Close()
	dir := t.TempDir()
	s, err := OpenTrafficStore(dir)
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	if err = l.SetTrafficStore(s); err != nil {
		t.Fatal(err)
	}
	token := sessionToken(t, l)
	l.Ready(token)
	stateIs(t, l, token, "assigned")
	l.mu.Lock()
	m := l.matches[l.sessions[token].match]
	w, matchID := m.worker, m.id
	l.mu.Unlock()
	pid := p.slots[0].worker.cmd.Process.Pid
	req := captureRequest{strings.Repeat("a", 32), "local-1", matchID, 30, 512}
	if _, code := s.begin(req, w); code != 202 {
		t.Fatal(code)
	}
	waitCapture(t, s, req.ID, "running")
	conn, err := net.DialUDP("udp4", nil, &net.UDPAddr{IP: net.ParseIP("127.0.0.1"), Port: port})
	if err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 600; i++ {
		if _, err = conn.Write([]byte{255}); err != nil {
			t.Fatal(err)
		}
		time.Sleep(time.Millisecond)
	}
	conn.Close()
	deadline := time.Now().Add(6 * time.Second)
	for time.Now().Before(deadline) {
		rec, _ := s.snapshot(req.ID)
		if rec.Report != nil && len(rec.Report.Events) == 512 {
			break
		}
		time.Sleep(10 * time.Millisecond)
	}
	rec, _ := s.snapshot(req.ID)
	if rec.Report == nil || len(rec.Report.Events) != 512 || rec.Report.RX.Packets < 512 || rec.Report.Dropped == 0 {
		t.Fatal("large stdin report failed", rec)
	}
	if err = l.Leave(token); err != nil {
		t.Fatal(err)
	}
	rec = waitCapture(t, s, req.ID, "saved")
	waitCaptureDone(t, s)
	if rec.Report.Status != "completed" || rec.Report.Reason != "stopped" {
		t.Fatal("release lost final capture")
	}
	// Release/RESET retains the completed report on the host, and reusing the
	// same worker process must create a fresh zero-count capture for the new match.
	l.Ready(token)
	stateIs(t, l, token, "assigned")
	l.mu.Lock()
	m = l.matches[l.sessions[token].match]
	w, matchID = m.worker, m.id
	l.mu.Unlock()
	if p.slots[0].worker.cmd.Process.Pid != pid {
		t.Fatal("worker was not reused")
	}
	next := captureRequest{strings.Repeat("b", 32), "local-1", matchID, 2, 16}
	if _, code := s.begin(next, w); code != 202 {
		t.Fatal(code)
	}
	running := waitCapture(t, s, next.ID, "running")
	if running.Report.RX.Packets != 0 {
		t.Fatal("previous capture counts leaked")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	s.beforeRelease(ctx, next.Match)
	cancel()
	waitCapture(t, s, next.ID, "saved")
	waitCaptureDone(t, s)
	l.Close()
	s.Close()
	restored, err := OpenTrafficStore(dir)
	if err != nil {
		t.Fatal(err)
	}
	defer restored.Close()
	saved, _ := restored.snapshot(req.ID)
	if saved.Status != "saved" || saved.Report.RX.Packets < 512 {
		t.Fatal("restart lost saved data")
	}
}
