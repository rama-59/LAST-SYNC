// AOI の部分更新、再起動、予約の固定と private stdin の境界を検証する。
package lobby

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http/httptest"
	"os"
	"strings"
	"testing"
	"time"
)

// testInterestOptions は以前から保存されている有限距離の AOI 設定例を返す。
func testInterestOptions() interestOptions {
	return interestOptions{60, 70, 100, 110, 120, 150, 120, 32}
}

// interestRequest はその時点の版を使う AOI だけの更新要求を作る。
func interestRequest(s *NetworkPolicyStore, id int, aoi interestOptions) networkPolicyRequest {
	return networkPolicyRequest{ID: fmt.Sprintf("%032x", id), Instance: s.state.Instance, Revision: s.state.Revision, AOI: &aoi}
}

// TestInterestPolicySparsePersistence は両設定群の個別保存と旧形式ジャーナルの再生を確認する。
func TestInterestPolicySparsePersistence(t *testing.T) {
	s, path := networkFixture(t)
	settings := testNetworkSettings()
	legacy := networkRequest(s, 1, settings)
	if _, code := s.submit(legacy); code != 200 {
		t.Fatal(code)
	}
	legacyData, err := os.ReadFile(path)
	if err != nil || strings.Contains(string(legacyData), `"aoi"`) {
		t.Fatal("legacy wire format changed")
	}
	aoi := testInterestOptions()
	request := interestRequest(s, 2, aoi)
	if _, code := s.submit(request); code != 200 || s.state.Revision != 3 || *s.state.Settings != settings || *s.state.AOI != aoi {
		t.Fatal("sparse save lost settings")
	}
	l := &Lobby{networkPolicy: s}
	frozen := l.reservedNetworkPolicyLocked()
	aoi.NearEnter = 50
	aoi.FarEnter, aoi.FarExit = -1, -1
	if _, code := s.submit(interestRequest(s, 3, aoi)); code != 200 {
		t.Fatal(code)
	}
	latest := networkRequest(s, 4, networkSettings{6, 70, 2, 200, 80})
	if _, code := s.submit(latest); code != 200 || *s.state.AOI != aoi {
		t.Fatal("settings edit replaced AOI")
	}
	if frozen.Revision != 3 || *frozen.Settings != settings || *frozen.AOI != testInterestOptions() {
		t.Fatal("reservation changed")
	}
	old := s.state.copy()
	s.Close()
	reopened, err := OpenNetworkPolicy(path)
	if err != nil {
		t.Fatal(err)
	}
	defer reopened.Close()
	if reopened.state.Revision != old.Revision || *reopened.state.Settings != *old.Settings || *reopened.state.AOI != *old.AOI || reopened.state.Instance == old.Instance {
		t.Fatal("restart lost state")
	}
	if _, code := reopened.submit(request); code != 200 {
		t.Fatal("committed retry failed")
	}
	conflict := request.copy()
	conflict.AOI.LingerTicks++
	if _, code := reopened.submit(conflict); code != 409 {
		t.Fatal("conflicting id accepted")
	}
	unchanged := interestRequest(reopened, 5, aoi)
	v, code := reopened.submit(unchanged)
	if code != 200 || v.(networkPolicyResult).Status != "unchanged" || reopened.state.Revision != old.Revision {
		t.Fatal("same settings changed revision")
	}
}

// TestInterestPolicyOnlyAndUncertainWrite は通信設定が未保存でも AOI を予約し、保存失敗時に旧値を保つ。
func TestInterestPolicyOnlyAndUncertainWrite(t *testing.T) {
	s, _ := networkFixture(t)
	aoi := testInterestOptions()
	request := interestRequest(s, 1, aoi)
	if _, code := s.submit(request); code != 200 || s.state.Settings != nil || !s.state.Configured {
		t.Fatal("AOI-only save failed")
	}
	request.AOI.NearEnter = 1
	if s.state.AOI.NearEnter != 60 {
		t.Fatal("caller mutated saved state")
	}
	l := &Lobby{networkPolicy: s}
	frozen := l.reservedNetworkPolicyLocked()
	if frozen == nil || frozen.Settings != nil || *frozen.AOI != aoi {
		t.Fatal("AOI-only reservation missing")
	}
	if err := applyReservedNetworkPolicy(context.Background(), nil, "test", frozen); err != nil {
		t.Fatal("AOI tried runtime settings")
	}
	s.file.Close()
	aoi.NearEnter = 40
	if _, code := s.submit(interestRequest(s, 2, aoi)); code != 503 || !s.failed || s.state.AOI.NearEnter != 60 {
		t.Fatal("uncertain update leaked")
	}
	if l.networkPolicyReadyLocked() {
		t.Fatal("failed storage accepts reservation")
	}
}

// TestInterestPolicyCombinedAndReplayIntegrity は両群の同時保存と未編集群の改竄検出を確認する。
func TestInterestPolicyCombinedAndReplayIntegrity(t *testing.T) {
	s, path := networkFixture(t)
	settings, aoi := testNetworkSettings(), testInterestOptions()
	request := networkRequest(s, 1, settings)
	request.AOI = &aoi
	if _, code := s.submit(request); code != 200 || s.state.Revision != 2 {
		t.Fatal("combined update failed")
	}
	next := settings
	next.Delay++
	if _, code := s.submit(networkRequest(s, 2, next)); code != 200 {
		t.Fatal("second save failed")
	}
	s.Close()
	reopened, err := OpenNetworkPolicy(path)
	if err != nil {
		t.Fatal(err)
	}
	if *reopened.state.Settings != next || *reopened.state.AOI != aoi {
		t.Fatal("combined replay changed state")
	}
	reopened.Close()
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	lines := strings.Split(strings.TrimSpace(string(data)), "\n")
	var rec networkPolicyRecord
	if err := json.Unmarshal([]byte(lines[1]), &rec); err != nil {
		t.Fatal(err)
	}
	rec.Result.State.AOI.NearEnter--
	altered, _ := json.Marshal(rec)
	if err := os.WriteFile(path, []byte(lines[0]+"\n"+string(altered)+"\n"), 0600); err != nil {
		t.Fatal(err)
	}
	if bad, err := OpenNetworkPolicy(path); err == nil {
		bad.Close()
		t.Fatal("replay accepted changed untouched AOI")
	}
}

// TestInterestPolicyStrictAPI は省略群の保持と、未知・重複・null・不正範囲の拒否を検証する。
func TestInterestPolicyStrictAPI(t *testing.T) {
	s, _ := networkFixture(t)
	a := &AdminEndpoint{lobby: &Lobby{networkPolicy: s}}
	data, _ := json.Marshal(interestRequest(s, 1, testInterestOptions()))
	body := string(data)
	call := func(body string) *httptest.ResponseRecorder {
		r := httptest.NewRequest("POST", "/v1/network-policy", strings.NewReader(body))
		r.Header.Set("Content-Type", "application/json")
		w := httptest.NewRecorder()
		if !a.handleNetworkPolicy(w, r) {
			t.Fatal("route")
		}
		return w
	}
	for _, bad := range []string{
		strings.Replace(body, `"nearEnter":60,`, "", 1),
		strings.Replace(body, `"nearEnter":60`, `"nearEnter":null`, 1),
		strings.Replace(body, `"nearEnter":60`, `"nearEnter":-1`, 1),
		strings.Replace(body, `"nearEnter":60`, `"nearEnter":71`, 1),
		strings.Replace(body, `"farEnter":100`, `"farEnter":59`, 1),
		strings.Replace(body, `"farExit":110`, `"farExit":99`, 1),
		strings.Replace(body, `"farExit":110`, `"farExit":1e999`, 1),
		strings.Replace(body, `"coneEnterDeg":120`, `"coneEnterDeg":0`, 1),
		strings.Replace(body, `"coneExitDeg":150`, `"coneExitDeg":119`, 1),
		strings.Replace(body, `"coneExitDeg":150`, `"coneExitDeg":361`, 1),
		strings.Replace(body, `"lingerTicks":120`, `"lingerTicks":4294967296`, 1),
		strings.Replace(body, `"lingerTicks":120`, `"lingerTicks":1.5`, 1),
		strings.Replace(body, `"maxOthers":32`, `"maxOthers":33`, 1),
		strings.Replace(body, `"maxOthers":32`, `"maxOthers":0`, 1),
		strings.Replace(body, `"maxOthers":32`, `"maxOthers":32,"maxOthers":1`, 1),
		strings.Replace(body, `"aoi":`, `"settings":null,"aoi":`, 1),
		strings.Replace(body, `"aoi":`, `"extra":true,"aoi":`, 1),
	} {
		if w := call(bad); w.Code != 400 {
			t.Fatalf("accepted %s: %d %s", bad, w.Code, w.Body.String())
		}
	}
	if w := call(body); w.Code != 200 {
		t.Fatal(w.Code, w.Body.String())
	}
	for i, angles := range [][2]float64{{0, 0}, {360, 360}} {
		aoi := testInterestOptions()
		aoi.ConeEnterDegrees, aoi.ConeExitDegrees = angles[0], angles[1]
		data, _ := json.Marshal(interestRequest(s, i+2, aoi))
		if w := call(string(data)); w.Code != 200 {
			t.Fatal(w.Code, w.Body.String())
		}
	}
}

// TestInterestPolicyFrozenAllocation は AOI だけの保存でも待機中の予約へ後続の編集が混入しないことを確認する。
func TestInterestPolicyFrozenAllocation(t *testing.T) {
	for _, transport := range []string{"http", "tcp"} {
		t.Run(transport, func(t *testing.T) {
			base := &fakeProvider{make(chan Event, 100), make(chan Spec, 100), make(chan error, 100), make(chan Worker, 100), &fakeWorker{admitted: map[string]string{}}}
			l, err := New(DefaultConfig(), base)
			if err != nil {
				t.Fatal(err)
			}
			t.Cleanup(func() { l.Close() })
			s, _ := networkFixture(t)
			if err = l.SetNetworkPolicy(s); err != nil {
				t.Fatal(err)
			}
			first := testInterestOptions()
			s.submit(interestRequest(s, 1, first))
			var a string
			if transport == "tcp" {
				address := StartTCPTest(t, l, DefaultTCPConfig())
				firstClient, secondClient := DialTCPTest(t, address), DialTCPTest(t, address)
				firstClient.Join(t, l, "first")
				secondClient.Join(t, l, "second")
				firstClient.Ready(t, 1)
				secondClient.Ready(t, 1)
				a = firstClient.token
			} else {
				var b string
				a, b = sessionToken(t, l), sessionToken(t, l)
				l.Ready(a)
				l.Ready(b)
			}
			spec := receiveSpec(t, base)
			if spec.AOI == nil || *spec.AOI != first {
				t.Fatal("missing frozen AOI")
			}
			next := first
			next.FarExit = 160
			l.mu.Lock()
			s.submit(interestRequest(s, 2, next))
			l.mu.Unlock()
			base.gate <- nil
			stateIs(t, l, a, "assigned")
			if *spec.AOI != first {
				t.Fatal("pending reservation changed")
			}
		})
	}
}

// TestInterestWorkerPrepare はマップ有無、プロセス再利用、無効値の起動前拒否を実パイプで確認する。
func TestInterestWorkerPrepare(t *testing.T) {
	p := processProvider(t, "verify-aoi")
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	aoi := testInterestOptions()
	spec := Spec{MatchID: "first", Initial: 1, Capacity: 2, Wait: time.Second, AOI: &aoi}
	w, err := p.Acquire(ctx, spec)
	if err != nil {
		t.Fatal(err)
	}
	pid := w.(*processWorker).cmd.Process.Pid
	if err = p.Release(ctx, w); err != nil {
		t.Fatal(err)
	}
	spec.MatchID, spec.MapID = "second", "copper-yard"
	w, err = p.Acquire(ctx, spec)
	if err != nil || w.(*processWorker).cmd.Process.Pid != pid {
		t.Fatal("mapped reuse failed", err)
	}
	if err = p.Release(ctx, w); err != nil {
		t.Fatal(err)
	}
	aoi.MaxOthers = 33
	if _, err = p.Acquire(ctx, spec); err == nil {
		t.Fatal("invalid AOI accepted")
	}
}
