// ローカルのバトルワーカープロセスの起動、割り当てと解放を検証するテスト。

// テスト実行ファイル自身を子プロセスとして起動し、実パイプでワーカー制御プロトコルを検証する。
package lobby

import (
	"bufio"
	"context"
	"encoding/base64"
	"fmt"
	"os"
	"strconv"
	"strings"
	"testing"
	"time"
)

// TestWorkerProcessは子プロセスとして呼び出された場合だけ模擬ワーカーとして動く。
// C++ビルドや実VMなしで、実パイプ・ACK・プロセス再利用・失敗を検証する。
func TestWorkerProcess(t *testing.T) {
	marker := -1
	for i, a := range os.Args {
		if a == "hklobby-test-worker" {
			marker = i
			break
		}
	}
	if marker < 0 {
		return
	}
	mode := "normal"
	if marker+1 < len(os.Args) {
		mode = os.Args[marker+1]
	}
	match := ""
	scan := bufio.NewScanner(os.Stdin)
	for scan.Scan() {
		f := strings.Fields(scan.Text())
		if len(f) == 0 {
			continue
		}
		switch f[0] {
		case "lobby-prepare":
			match = f[1]
			if mode == "verify-mode" {
				selected := byte(1)
				if match == "mode5" {
					selected = 5
				}
				if len(f) != 10 || f[7] != mapForMode(selected) || f[8] != fmt.Sprintf("mode=%d", selected) || !strings.HasPrefix(f[9], "aoi=") {
					os.Exit(3)
				}
			}
			if mode == "verify-aoi" {
				data, err := base64.RawURLEncoding.DecodeString(strings.TrimPrefix(f[len(f)-1], "aoi="))
				var got interestOptions
				want := testInterestOptions()
				expectedFields := 8
				if match == "second" {
					expectedFields = 9
				}
				if len(f) != expectedFields || !strings.HasPrefix(f[len(f)-1], "aoi=") || err != nil || networkJSON(data, &got) != nil || got != want {
					os.Exit(3)
				}
			}
			if mode == "exit" {
				os.Exit(2)
			}
			if mode != "silent" {
				fmt.Println("HKLOBBY READY", match)
			}
		case "lobby-admit":
			fmt.Println("HKLOBBY ADMIT", match, f[1])
			fmt.Println("HKLOBBY JOIN", match, f[1], "7")
		case "lobby-revoke":
			if mode == "delayed-revoke" || mode == "missing-revoke" {
				fmt.Println("HKLOBBY REVOKE old-match", f[1])
				fmt.Println("HKLOBBY REVOKE", match, "wrong-member")
			}
			if mode == "delayed-revoke" {
				time.Sleep(150 * time.Millisecond)
			}
			if mode != "missing-revoke" {
				fmt.Println("HKLOBBY REVOKE", match, f[1])
			}
		case "lobby-admin":
			fmt.Println("HKLOBBY ADMIN", f[1], 200, base64.RawStdEncoding.EncodeToString([]byte(`{"instance_id":"pipe-test"}`)))
		case "lobby-reset":
			fmt.Println("HKLOBBY RESET")
		}
	}
	// race 検査の終了待機を通常テストでも再現し、終了通知より先に電源停止しないことを確かめる。
	if mode == "delayed-exit" {
		time.Sleep(1100 * time.Millisecond)
	}
	os.Exit(0)
}

// processProviderはテスト実行ファイルをワーカー役として設定し、指定モードの応答遅延・無応答・終了を再現する。
func processProvider(t *testing.T, mode string) *LocalProvider {
	t.Helper()
	exe, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	p, err := NewLocalProvider(ProcessConfig{Executable: exe, Args: []string{"-test.run=^TestWorkerProcess$", "--", "hklobby-test-worker", mode}, Host: "127.0.0.1", BasePort: 27015, Count: 1})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { p.Close() })
	return p
}

// TestLocalProviderAcknowledgementsAndReuseはREADY/ADMIT/REVOKE/RESETの応答後に同じプロセスを次の試合へ再利用できることを確認する。
func TestLocalProviderAcknowledgementsAndReuse(t *testing.T) {
	p := processProvider(t, "normal")
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	spec := Spec{"", "first", 2, 4, time.Second, 2 * time.Second, 0, nil, 0}
	w, err := p.Acquire(ctx, spec)
	if err != nil {
		t.Fatal(err)
	}
	pid := w.(*processWorker).cmd.Process.Pid
	if err = w.Admit(ctx, "12", strings.Repeat("a", 32), true); err != nil {
		t.Fatal(err)
	}
	select {
	case e := <-p.Events():
		if e.MatchID != "first" || e.Kind != "JOIN" || e.MemberID != "12" {
			t.Fatal("wrong event")
		}
	case <-ctx.Done():
		t.Fatal("no join event")
	}
	if err = w.Revoke(ctx, "12"); err != nil {
		t.Fatal(err)
	}
	if err = p.Release(ctx, w); err != nil {
		t.Fatal(err)
	}
	spec.MatchID = "second"
	w2, err := p.Acquire(ctx, spec)
	if err != nil {
		t.Fatal(err)
	}
	if w2.(*processWorker).cmd.Process.Pid != pid {
		t.Fatal("worker was not reused")
	}
	if err = p.Release(ctx, w2); err != nil {
		t.Fatal(err)
	}
}

// TestLocalProviderRevokeWaitsForMatchingAcknowledgementは別試合・別参加者の応答を無視し、正しい取消応答または期限切れまで待つことを確認する。
func TestLocalProviderRevokeWaitsForMatchingAcknowledgement(t *testing.T) {
	for _, mode := range []string{"delayed-revoke", "missing-revoke"} {
		t.Run(mode, func(t *testing.T) {
			p := processProvider(t, mode)
			ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
			defer cancel()
			w, err := p.Acquire(ctx, Spec{MatchID: "current", Initial: 1, Capacity: 2})
			if err != nil {
				t.Fatal(err)
			}
			if err = w.Admit(ctx, "12", strings.Repeat("a", 32), true); err != nil {
				t.Fatal(err)
			}
			timeout := time.Second
			if mode == "missing-revoke" {
				timeout = 100 * time.Millisecond
			}
			revokeCtx, revokeCancel := context.WithTimeout(ctx, timeout)
			defer revokeCancel()
			started := time.Now()
			err = w.Revoke(revokeCtx, "12")
			if mode == "delayed-revoke" {
				if err != nil {
					t.Fatal(err)
				}
				if time.Since(started) < 100*time.Millisecond {
					t.Fatal("revoke completed before matching cleanup acknowledgement")
				}
			} else if err == nil {
				t.Fatal("missing matching revoke acknowledgement accepted")
			}
			p.mu.Lock()
			busy := p.slots[0].busy
			p.mu.Unlock()
			if !busy {
				t.Fatal("revoke made worker reusable before reset")
			}
			if err = p.Release(ctx, w); err != nil {
				t.Fatal(err)
			}
		})
	}
}

// TestLocalProviderPrepareTimeoutAndCrashは準備時の無応答・プロセス終了を失敗として扱い、次の取得でも未準備ワーカーを返さないことを確認する。
func TestLocalProviderPrepareTimeoutAndCrash(t *testing.T) {
	for _, mode := range []string{"silent", "exit"} {
		t.Run(mode, func(t *testing.T) {
			p := processProvider(t, mode)
			for i := 0; i < 2; i++ {
				ctx, cancel := context.WithTimeout(context.Background(), 200*time.Millisecond)
				_, err := p.Acquire(ctx, Spec{MatchID: "attempt" + strconv.Itoa(i), Initial: 2, Capacity: 2})
				cancel()
				if err == nil {
					t.Fatal("unready worker allocated")
				}
			}
		})
	}
}

// TestLocalProviderStartupFailureは実行ファイルが存在しない場合に失敗し、再試行用の枠が残ることを確認する。
func TestLocalProviderStartupFailure(t *testing.T) {
	p, err := NewLocalProvider(ProcessConfig{Executable: "nonexistent-hk-worker-executable", Host: "127.0.0.1", BasePort: 27015, Count: 1})
	if err != nil {
		t.Fatal(err)
	}
	defer p.Close()
	for i := 0; i < 2; i++ {
		ctx, cancel := context.WithTimeout(context.Background(), time.Second)
		_, err = p.Acquire(ctx, Spec{MatchID: "attempt"})
		cancel()
		if err == nil {
			t.Fatal("missing executable succeeded")
		}
	}
}

// TestProtocolRejectsMalformedAndSecretStdoutは通常ログや壊れたHKLOBBY行をイベントにせず、改行入り識別子や不正トークンも拒否することを確認する。
func TestProtocolRejectsMalformedAndSecretStdout(t *testing.T) {
	p := &LocalProvider{events: make(chan Event, 10), done: make(chan struct{})}
	w := &processWorker{owner: p, waits: map[string]chan struct{}{}}
	for _, line := range []string{"log arbitrary secret", "HKLOBBY JOIN old token", "HKLOBBY JOIN bad/id 1 1", "HKLOBBY JOIN ok 1 nope", "HKLOBBY LEFT ok", "HKLOBBY START ok extra"} {
		w.readLine(line)
	}
	select {
	case <-p.events:
		t.Fatal("malformed line became event")
	default:
	}
	if identifier("bad\ncommand") || hexToken(strings.Repeat("g", 32), 32) {
		t.Fatal("unsafe command accepted")
	}
}

func TestAdminPipeCorrelation(t *testing.T) {
	p := processProvider(t, "normal")
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	worker, err := p.Acquire(ctx, Spec{"", "admin-test", 2, 4, time.Second, time.Second, 0, nil, 0})
	if err != nil {
		t.Fatal(err)
	}
	code, body, err := worker.(adminWorker).Admin(ctx, "GET", "/v1/state", nil)
	if err != nil || code != 200 || string(body) != `{"instance_id":"pipe-test"}` {
		t.Fatal("admin pipe reply", code, err)
	}
	code, _, err = worker.(*processWorker).AdminForMatch(ctx, "old-match", "GET", "/v1/state", nil)
	if err != nil || code != 409 {
		t.Fatal("stale match accepted")
	}

	if err = p.Release(ctx, worker); err != nil {
		t.Fatal(err)
	}
}
