// 選択されたマップの実ワーカーへの引き渡しを検証するテスト。

package lobby

import (
	"context"
	"encoding/json"
	"fmt"
	"net"
	"os"
	"path/filepath"
	"testing"
	"time"
)

func TestRealWorkerSelectedMaps(t *testing.T) {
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
	catalog := filepath.Join(root, "Data", "Maps", "server-catalog.json")
	p, err := NewLocalProvider(ProcessConfig{Executable: binary, Args: []string{"--lobby-managed", "--max-players=100", "--port={port}", "--map-catalog=" + catalog}, Directory: root, Host: "127.0.0.1", BasePort: port, Count: 1})
	if err != nil {
		t.Fatal(err)
	}
	defer p.Close()
	hashes := map[string]string{}
	pid := 0
	for i, id := range []string{"copper-yard", "solstice-court", "copper-basin-100", "shale-delta-100", "copper-yard"} {
		ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		spec := Spec{MapID: id, MatchID: fmt.Sprintf("map-%d", i), Initial: 1, Capacity: 100, Wait: time.Minute}
		w, err := p.Acquire(ctx, spec)
		if err != nil {
			cancel()
			t.Fatal(err)
		}
		if pid != 0 && p.slots[0].worker.cmd.Process.Pid != pid {
			t.Fatal("worker not reused")
		}
		pid = p.slots[0].worker.cmd.Process.Pid
		code, body, err := w.(adminWorker).Admin(ctx, "GET", "/v1/map/manifest", nil)
		if err != nil || code != 200 {
			cancel()
			t.Fatal(code, err)
		}
		var response struct {
			Manifest struct {
				Hash string `json:"sha256"`
			} `json:"manifest"`
		}
		if json.Unmarshal(body, &response) != nil || response.Manifest.Hash == "" {
			t.Fatal("manifest")
		}
		if old := hashes[id]; old != "" && old != response.Manifest.Hash {
			t.Fatal("reuse changed map")
		}
		hashes[id] = response.Manifest.Hash
		if err = p.Release(ctx, w); err != nil {
			t.Fatal(err)
		}
		cancel()
	}
	if hashes["copper-yard"] == hashes["solstice-court"] {
		t.Fatal("selected map ignored")
	}
}
