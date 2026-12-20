// 管理操作の受付、実行と監査記録を検証するテスト。

package lobby

import (
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

// waitControlは完了状態を待つだけで操作を再送しない。
func waitControl(t *testing.T, a *adminOperations, id string) controlResult {
	t.Helper()
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		a.mu.Lock()
		result := a.records[id].Result
		a.mu.Unlock()
		if result.Status != "pending" {
			return result
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatal("operation timed out")
	return controlResult{}
}

// TestAdminKickIdentityAuditAndReconnectは待機・試合中キック、重複・古い対象・再入室を検証する。
func TestAdminKickIdentityAuditAndReconnect(t *testing.T) {
	l, p := setup(t, 2)
	path := filepath.Join(t.TempDir(), "audit.jsonl")
	a, err := openAdminOperations(l, path)
	if err != nil {
		t.Fatal(err)
	}
	defer a.close()
	token := sessionToken(t, l)
	l.mu.Lock()
	id := l.sessions[token].member
	l.mu.Unlock()
	empty := ""
	r := controlRequest{RequestID: strings.Repeat("a", 32), InstanceID: a.instance, MatchID: &empty, PlayerID: id, Reason: "synthetic"}
	if _, code := a.submit("kick", r); code != 202 {
		t.Fatal(code)
	}
	if result := waitControl(t, a, r.RequestID); result.Status != "applied" {
		t.Fatal(result.Status)
	}
	if _, err := l.State(token); err != ErrSession {
		t.Fatal("old session retained")
	}
	if result, code := a.submit("kick", r); code != 200 || result.Status != "applied" {
		t.Fatal("duplicate")
	}
	r.Reason = "changed"
	if _, code := a.submit("kick", r); code != 409 {
		t.Fatal("conflicting ID")
	}
	first, second := sessionToken(t, l), sessionToken(t, l)
	l.Ready(first)
	l.Ready(second)
	spec := receiveSpec(t, p)
	p.gate <- nil
	stateIs(t, l, first, "assigned")
	l.mu.Lock()
	id = l.sessions[first].member
	l.mu.Unlock()
	r = controlRequest{RequestID: strings.Repeat("b", 32), InstanceID: a.instance, MatchID: &empty, PlayerID: id}
	a.submit("kick", r)
	if waitControl(t, a, r.RequestID).Status != "rejected" {
		t.Fatal("stale match accepted")
	}
	r.RequestID = strings.Repeat("c", 32)
	r.MatchID = &spec.MatchID
	a.submit("kick", r)
	if waitControl(t, a, r.RequestID).Status != "applied" {
		t.Fatal("match kick")
	}
	p.worker.mu.Lock()
	_, present := p.worker.admitted[id]
	p.worker.mu.Unlock()
	if present {
		t.Fatal("ticket retained")
	}
	raw, err := os.ReadFile(path)
	if err != nil || strings.Contains(string(raw), "address") || !strings.Contains(string(raw), "synthetic") {
		t.Fatal("audit shape")
	}
}

// TestAdminCancelPhasesAndRecoveryは準備中・待機中・進行中を終了し、監査復元後も同じIDを再実行しない。
func TestAdminCancelPhasesAndRecovery(t *testing.T) {
	for _, phase := range []string{"preparing", "waiting", "running"} {
		t.Run(phase, func(t *testing.T) {
			l, p := setup(t, 2)
			first, second := sessionToken(t, l), sessionToken(t, l)
			l.Ready(first)
			l.Ready(second)
			spec := receiveSpec(t, p)
			if phase != "preparing" {
				p.gate <- nil
				stateIs(t, l, first, "assigned")
			}
			if phase == "running" {
				l.mu.Lock()
				l.matches[spec.MatchID].started = true
				l.mu.Unlock()
			}
			path := filepath.Join(t.TempDir(), "audit.jsonl")
			a, err := openAdminOperations(l, path)
			if err != nil {
				t.Fatal(err)
			}
			request := controlRequest{RequestID: strings.Repeat("d", 32), InstanceID: a.instance, MatchID: &spec.MatchID}
			a.submit("cancel", request)
			if waitControl(t, a, request.RequestID).Status != "applied" {
				t.Fatal("cancel")
			}
			stateIs(t, l, first, "idle")
			a.close()
			a, err = openAdminOperations(l, path)
			if err != nil {
				t.Fatal(err)
			}
			defer a.close()
			if result, code := a.submit("cancel", request); code != 200 || result.Status != "applied" {
				t.Fatal("replayed operation")
			}
		})
	}
}

// TestAuditPendingRecoveryAndFailClosedは未確定・容量・書込み失敗を成功に変換しない。
func TestAuditPendingRecoveryAndFailClosed(t *testing.T) {
	l := &Lobby{ctx: context.Background()}
	path := filepath.Join(t.TempDir(), "audit.jsonl")
	empty := ""
	r := auditRecord{Time: 1, Operation: "kick", Request: controlRequest{RequestID: strings.Repeat("a", 32), MatchID: &empty}, Result: controlResult{RequestID: strings.Repeat("a", 32), Status: "pending"}}
	bytes, _ := json.Marshal(r)
	os.WriteFile(path, append(bytes, '\n'), 0600)
	a, err := openAdminOperations(l, path)
	if err != nil {
		t.Fatal(err)
	}
	if a.records[r.Request.RequestID].Result.Status != "unknown" {
		t.Fatal("pending replayed")
	}
	a.bytes = adminAuditLimit
	r.Request.RequestID = strings.Repeat("b", 32)
	r.Request.InstanceID = a.instance
	if _, code := a.submit("kick", r.Request); code != 503 {
		t.Fatal("size bound")
	}
	a.close()
	os.WriteFile(path, []byte("partial"), 0600)
	if a, err := openAdminOperations(l, path); err == nil {
		a.close()
		t.Fatal("partial accepted")
	}
}
