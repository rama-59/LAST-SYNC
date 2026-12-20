package lobby

import (
	"context"
	"encoding/json"
	"net"
	"os"
	"path/filepath"
	"testing"
	"time"
)

// Real subprocesses and control pipes, never VM/SSH. Covers stopped-save,
// lobby restart, first worker start, runtime override and same-process reuse.
func TestRealWorkerNetworkPolicyRestartAndReuse(t *testing.T) {
	binary := os.Getenv("HK_LOBBY_TEST_BINARY")
	if binary == "" {
		t.Skip("set HK_LOBBY_TEST_BINARY")
	}
	binary, _ = filepath.Abs(binary)
	root, _ := filepath.Abs("..")
	path := filepath.Join(t.TempDir(), "network.jsonl")
	store, err := OpenNetworkPolicy(path)
	if err != nil {
		t.Fatal(err)
	}
	desired := testNetworkSettings()
	if _, code := store.submit(networkRequest(store, 1, desired)); code != 200 {
		t.Fatal("stopped save failed")
	}
	store.Close()
	store, err = OpenNetworkPolicy(path)
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()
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
	cfg.PrepareTimeout = 5 * time.Second
	l, err := New(cfg, p)
	if err != nil {
		p.Close()
		t.Fatal(err)
	}
	defer l.Close()
	if err = l.SetNetworkPolicy(store); err != nil {
		t.Fatal(err)
	}
	if p.slots[0].worker != nil {
		t.Fatal("stopped save started a worker")
	}
	pid := 0
	for attempt := 0; attempt < 2; attempt++ {
		token := sessionToken(t, l)
		if err = l.Ready(token); err != nil {
			t.Fatal(err)
		}
		stateIs(t, l, token, "assigned")
		l.mu.Lock()
		match := l.matches[l.sessions[token].match]
		w := match.worker
		matchID := match.id
		l.mu.Unlock()
		current := p.slots[0].worker.cmd.Process.Pid
		if pid != 0 && pid != current {
			t.Fatal("worker was not reused")
		}
		pid = current
		ctx, cancel := context.WithTimeout(context.Background(), time.Second)
		code, data, err := w.(interface {
			AdminForMatch(context.Context, string, string, string, []byte) (int, []byte, error)
		}).AdminForMatch(ctx, matchID, "GET", "/v1/state", nil)
		var state struct {
			Instance string          `json:"instance_id"`
			Revision uint64          `json:"revision"`
			Settings networkSettings `json:"settings"`
		}
		if err != nil || code != 200 || json.Unmarshal(data, &state) != nil || state.Settings != desired {
			t.Fatal("saved settings not applied before admission", code, err, string(data))
		}
		// Saving another default leaves this live worker untouched.
		next := networkSettings{6, 55, 2, 200, 80}
		if attempt == 0 {
			l.mu.Lock()
			_, code = store.submit(networkRequest(store, 2, next))
			l.mu.Unlock()
			if code != 200 {
				t.Fatal("live save failed")
			}
			_, again, err := w.(adminWorker).Admin(ctx, "GET", "/v1/state", nil)
			var check struct {
				Settings networkSettings `json:"settings"`
			}
			if err != nil || json.Unmarshal(again, &check) != nil || check.Settings != desired {
				t.Fatal("next-match save changed runtime")
			}
			// An explicit runtime-only edit must be superseded on the next reuse.
			body, _ := json.Marshal(networkPolicyRequest{ID: "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee", Instance: state.Instance, Revision: state.Revision, Settings: &networkSettings{3, 20, 3, 100, 30}})
			if code, _, err = w.(adminWorker).Admin(ctx, "POST", "/v1/settings", body); err != nil || code != 200 {
				t.Fatal("runtime edit failed", code, err)
			}
			desired = next
		}
		cancel()
		if err = l.Leave(token); err != nil {
			t.Fatal(err)
		}
	}
}

func TestRealWorkerNetworkPolicyRejectAndRecover(t *testing.T) {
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
	p, err := NewLocalProvider(ProcessConfig{Executable: binary, Args: []string{"--lobby-managed", "--port={port}", "--max-players=4", "-snapshot-stagger=true"}, Directory: root, Host: "127.0.0.1", BasePort: port, Count: 1})
	if err != nil {
		t.Fatal(err)
	}
	cfg := DefaultConfig()
	cfg.Threshold = 1
	cfg.Capacity = 4
	l, err := New(cfg, p)
	if err != nil {
		p.Close()
		t.Fatal(err)
	}
	defer l.Close()
	s, _ := networkFixture(t)
	l.SetNetworkPolicy(s)
	bad := testNetworkSettings()
	bad.Snapshot = 6
	s.submit(networkRequest(s, 1, bad))
	token := sessionToken(t, l)
	l.Ready(token)
	stateIs(t, l, token, "idle")
	l.mu.Lock()
	matches := len(l.matches)
	l.mu.Unlock()
	if matches != 0 {
		t.Fatal("rejected settings published a match")
	}
	// The same stopped-settings API remains usable to correct the worker profile.
	l.mu.Lock()
	_, code := s.submit(networkRequest(s, 2, testNetworkSettings()))
	l.mu.Unlock()
	if code != 200 {
		t.Fatal("cannot correct failed settings")
	}
	if err = l.Ready(token); err != nil {
		t.Fatal(err)
	}
	stateIs(t, l, token, "assigned")
}
