// VM 上のワーカーへの接続、割り当てと解放を検証するテスト。

// ローカルの模擬管理APIでVM設定の照合と公開接続先の選択を検証する。実VMへの接続試験ではない。
package lobby

import (
	"context"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

// VMFixtureは一時認証ファイルとローカル管理APIを用意する。外部SSHの起動を必要とする試験では別途プロセスを差し替える。
func VMFixture(_test *testing.T, _handler http.HandlerFunc) (*VMProvider, VMConfig) {
	_test.Helper()
	server := httptest.NewServer(_handler)
	_test.Cleanup(server.Close)
	directory := _test.TempDir()
	credential := filepath.Join(directory, "credential")
	if err := os.WriteFile(credential, []byte(strings.Repeat("a", 64)), 0600); err != nil {
		_test.Fatal(err)
	}
	cfg := VMConfig{LegacyURL: server.URL, TokenFile: credential, RoomID: "2b54d7c0588ab812",
		GuestHost: "192.168.122.169", RelayHost: "192.168.0.14", GuestUser: "rama0509", IdentityFile: credential,
		KnownHostsFile: credential, PublicHost: "203.0.113.22", PublicPort: 55001}
	provider, err := NewVMProvider(cfg)
	if err != nil {
		_test.Fatal(err)
	}
	_test.Cleanup(func() { provider.Close() })
	return provider, cfg
}

const READY_VM_ROOM = `{"id":"2b54d7c0588ab812","vm":"hklobby-2b54d7c0588ab812","state":"ready","port":55001,"guest_ip":"192.168.122.169","endpoint":{"host":"192.168.0.14","port":55001,"transport":"udp"}}`

// TestVMProviderRejectsUnreadyChangedAndMalformedRoomsは管理情報の不一致・準備未完了・不正JSONを、ワーカー起動や枠予約より前に拒否することを確認する。
func TestVMProviderRejectsUnreadyChangedAndMalformedRooms(t *testing.T) {
	for _, body := range []string{
		strings.Replace(READY_VM_ROOM, `"state":"ready"`, `"state":"starting"`, 1),
		strings.ReplaceAll(READY_VM_ROOM, "55001", "55002"),
		strings.Replace(READY_VM_ROOM, "192.168.122.169", "192.168.122.170", 1),
		strings.Replace(READY_VM_ROOM, "192.168.0.14", "192.168.0.15", 1),
		strings.Replace(READY_VM_ROOM, `"vm":"hklobby-`, `"vm":"foreign-`, 1),
		strings.Replace(READY_VM_ROOM, `"id":"2b54`, `"id":"aaaa`, 1),
		strings.Replace(READY_VM_ROOM, `"endpoint":{`, `"ignored":{`, 1),
		strings.Replace(READY_VM_ROOM, `"transport":"udp"`, `"transport":"tcp"`, 1),
		`{}`, READY_VM_ROOM + `{}`, strings.Repeat(" ", 16385) + READY_VM_ROOM,
	} {
		t.Run(body[:min(len(body), 30)], func(t *testing.T) {
			provider, _ := VMFixture(t, func(w http.ResponseWriter, r *http.Request) { w.Write([]byte(body)) })
			ctx, cancel := context.WithTimeout(context.Background(), time.Second)
			defer cancel()
			if _, err := provider.Acquire(ctx, Spec{MatchID: "test"}); err == nil {
				t.Fatal("accepted mismatched/unready VM")
			}
			if provider.process.slots[0].worker != nil || provider.process.slots[0].busy {
				t.Fatal("started or reserved worker before private room validation")
			}
		})
	}
}

// TestVMProviderPrivateLookupAndAcknowledgedReuseは管理APIの認証要求、公開UDP接続先、応答確認後のワーカー再利用を検証する。SSH実行だけを模擬プロセスに置き換える。
func TestVMProviderPrivateLookupAndAcknowledgedReuse(t *testing.T) {
	provider, _ := VMFixture(t, func(w http.ResponseWriter, r *http.Request) {
		if r.Method != "GET" || r.URL.Path != "/rooms/2b54d7c0588ab812" ||
			r.Header.Get("Authorization") != "Bearer "+strings.Repeat("a", 64) {
			t.Error("wrong private API request")
		}
		w.Write([]byte(READY_VM_ROOM))
	})
	// Replace only the external SSH executable with the existing protocol fixture.
	// Production VM configuration never accepts an alternate executable.
	provider.process.Close()
	provider.process = processProvider(t, "normal")
	provider.process.cfg.Host = provider.cfg.PublicHost
	provider.process.cfg.BasePort = provider.cfg.PublicPort
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	spec := Spec{"", "home-first", 2, 6, time.Minute, 30 * time.Second, 10 * time.Second, nil, 0}
	worker, err := provider.Acquire(ctx, spec)
	if err != nil {
		t.Fatal(err)
	}
	if host, port := worker.Endpoint(); host != "203.0.113.22" || port != 55001 {
		t.Fatal("exposed private relay or guest endpoint")
	}
	if err := worker.Admit(ctx, "1", strings.Repeat("b", 32), true); err != nil {
		t.Fatal(err)
	}
	select {
	case event := <-provider.Events():
		if event.MatchID != "home-first" || event.Kind != "JOIN" {
			t.Fatal(event)
		}
	case <-ctx.Done():
		t.Fatal("missing guest event")
	}
	if err := provider.Release(ctx, worker); err != nil {
		t.Fatal(err)
	}
	spec.MatchID = "home-second"
	reused, err := provider.Acquire(ctx, spec)
	if err != nil || reused != worker {
		t.Fatal("managed stream was not reused", err)
	}
}

// TestVMProviderDoesNotFollowPrivateAPIRedirectは管理APIのリダイレクト先へアクセスせず、照会失敗として扱うことを確認する。
func TestVMProviderDoesNotFollowPrivateAPIRedirect(t *testing.T) {
	var reached bool
	other := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { reached = true }))
	defer other.Close()
	provider, _ := VMFixture(t, func(w http.ResponseWriter, r *http.Request) {
		http.Redirect(w, r, other.URL, http.StatusTemporaryRedirect)
	})
	if err := provider.CheckRoom(context.Background()); err == nil || reached {
		t.Fatal("followed private API redirect")
	}
}

// TestVMConfigurationRejectsInjectionAndPublicManagementAPIは管理APIの公開指定・危険なSSH引数・不正な接続先・余分な設定JSONを拒否することを確認する。
func TestVMConfigurationRejectsInjectionAndPublicManagementAPI(t *testing.T) {
	_, cfg := VMFixture(t, func(w http.ResponseWriter, r *http.Request) {})
	for _, mutate := range []func(*VMConfig){
		func(c *VMConfig) { c.LegacyURL = "http://example.com:8080" },
		func(c *VMConfig) { c.LegacyURL += "?credential=bad" },
		func(c *VMConfig) { c.RoomID = "../../admin" },
		func(c *VMConfig) { c.GuestHost = "example.com;id" },
		func(c *VMConfig) { c.GuestUser = "-oProxyCommand=id" },
		func(c *VMConfig) { c.PublicHost = "192.168.0.14" },
		func(c *VMConfig) { c.PublicPort = 54000 },
		func(c *VMConfig) { c.IdentityFile = "relative-key" },
	} {
		changed := cfg
		mutate(&changed)
		if p, err := NewVMProvider(changed); err == nil {
			p.Close()
			t.Fatal("accepted invalid configuration")
		}
	}
	path := filepath.Join(t.TempDir(), "vm.json")
	data, _ := json.Marshal(cfg)
	if err := os.WriteFile(path, append(data, []byte("\n{}")...), 0600); err != nil {
		t.Fatal(err)
	}
	if _, err := LoadVMConfig(path); err == nil {
		t.Fatal("accepted trailing config JSON")
	}
}
