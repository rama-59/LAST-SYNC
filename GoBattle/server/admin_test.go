// バトルサーバーの管理 HTTP API と操作受付を検証するテスト。

package server

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"hkframework/battle/protocol"
)

func TestAdminTimeoutRemainsQueryableAndLimits(t *testing.T) {
	battle, _, _ := testServer(t)
	endpoint, err := battle.StartAdmin("127.0.0.1:0", strings.Repeat("a", 64))
	if err != nil {
		t.Fatal(err)
	}
	defer endpoint.Close()
	command := adminTestCommand(t, battle, 77, Settings{6, 49, 1.25, 125, 60})
	body, _ := json.Marshal(command.change)
	makeRequest := func(path, method string, body []byte) *http.Request {
		request := httptest.NewRequest(method, "http://"+endpoint.Address()+path, bytes.NewReader(body))
		request.Host = endpoint.Address()
		request.RemoteAddr = "127.0.0.1:12345"
		request.Header.Set("Authorization", "Bearer "+strings.Repeat("a", 64))
		request.Header.Set("Content-Type", "application/json")
		return request
	}
	// HTTP側が時間切れでも、受付済み要求を未適用と断定しない。
	recorder := httptest.NewRecorder()
	endpoint.handle(recorder, makeRequest("/v1/settings", "POST", body))
	if recorder.Code != 504 {
		t.Fatal(recorder.Code)
	}
	if battle.settings != DefaultSettings() {
		t.Fatal("HTTP thread changed state")
	}
	battle.processAdmin()
	record, ok := endpoint.results[command.id]
	if !ok {
		t.Fatal("timed out request not recorded")
	}
	if record.result.reply.State.Settings.SnapshotIntervalTicks != 6 {
		t.Fatal("late apply")
	}
	if battle.applyAdmin(command).code != 200 {
		t.Fatal("same request replay")
	}
	if endpoint.revision != 2 {
		t.Fatal("timeout replay duplicated mutation")
	}
	// 状態取得も無制限に積まない。
	for len(endpoint.requests) < cap(endpoint.requests) {
		endpoint.requests <- adminCommand{reply: make(chan adminResult, 1)}
	}
	recorder = httptest.NewRecorder()
	endpoint.handle(recorder, makeRequest("/v1/state", "GET", nil))
	if recorder.Code != 503 {
		t.Fatal("queue limit missing")
	}
	for len(endpoint.requests) > 0 {
		<-endpoint.requests
	}
	endpoint.rateStart = time.Now()
	endpoint.rateCount = 20
	recorder = httptest.NewRecorder()
	endpoint.handle(recorder, makeRequest("/v1/state", "GET", nil))
	if recorder.Code != 429 {
		t.Fatal("rate limit missing")
	}
}

func TestAdminResultRetentionAndRevisionExhaustion(t *testing.T) {
	battle := adminFixture(t)
	for id := 1; id <= 140; id++ {
		if battle.applyAdmin(adminTestCommand(t, battle, id, DefaultSettings())).code != 200 {
			t.Fatal(id)
		}
	}
	if len(battle.admin.results) != 128 {
		t.Fatal("unbounded result retention")
	}
	if _, ok := battle.admin.results[fmt.Sprintf("%032x", 1)]; ok {
		t.Fatal("old result retained")
	}
	battle.admin.revision = 1<<53 - 1
	candidate := DefaultSettings()
	candidate.MaxRewindMS = 0
	if battle.applyAdmin(adminTestCommand(t, battle, 200, candidate)).code != 409 {
		t.Fatal("revision wrapped")
	}
}

func adminFixture(t *testing.T) *Server {
	t.Helper()
	battle, _, _ := testServer(t)
	battle.admin = &AdminEndpoint{instance: strings.Repeat("a", 32), revision: 1, requests: make(chan adminCommand, 16), results: make(map[string]adminRecord)}
	return battle
}
func adminTestCommand(t *testing.T, battle *Server, id int, settings Settings) adminCommand {
	t.Helper()
	raw, err := json.Marshal(settings)
	if err != nil {
		t.Fatal(err)
	}
	change := adminChange{RequestID: fmt.Sprintf("%032x", id), InstanceID: battle.admin.instance, ExpectedRevision: battle.admin.revision, Settings: raw}
	body, _ := json.Marshal(change)
	return adminCommand{operation: "apply", id: change.RequestID, change: change, digest: sha256.Sum256(body), reply: make(chan adminResult, 1)}
}
func TestAdminAtomicBoundaryAndReplay(t *testing.T) {
	battle := adminFixture(t)
	candidate := Settings{6, 49, 1.25, 125, 60}
	command := adminTestCommand(t, battle, 1, candidate)
	battle.admin.requests <- command
	if battle.settings != DefaultSettings() {
		t.Fatal("applied before boundary")
	}
	battle.tick = 30
	if err := battle.fixedUpdate(time.Now()); err != nil {
		t.Fatal(err)
	}
	result := <-command.reply
	if result.code != 200 {
		t.Fatal(result)
	}
	if battle.settings != candidate {
		t.Fatal("settings not applied")
	}
	if result.reply.State.AppliedTick != 30 {
		t.Fatal("wrong boundary")
	}
	if battle.networkRevision != 2 {
		t.Fatal("network revision")
	}
	duplicate := battle.applyAdmin(command)
	if duplicate.reply.State.Revision != 2 {
		t.Fatal("duplicate reapplied")
	}
	command.digest = sha256.Sum256([]byte("different"))
	if battle.applyAdmin(command).code != 409 {
		t.Fatal("id reuse accepted")
	}
	stale := adminTestCommand(t, battle, 2, DefaultSettings())
	stale.change.ExpectedRevision = 1
	if battle.applyAdmin(stale).code != 409 {
		t.Fatal("stale revision")
	}
	wrong := adminTestCommand(t, battle, 3, DefaultSettings())
	wrong.change.InstanceID = strings.Repeat("b", 32)
	if battle.applyAdmin(wrong).code != 409 {
		t.Fatal("wrong instance")
	}
	if battle.settings != candidate {
		t.Fatal("rejection mutated state")
	}
}

func TestAdminStrictSettingsAndNetworkQueue(t *testing.T) {
	battle := adminFixture(t)
	for id := uint32(2); id <= 4; id++ {
		battle.sessions[id] = &session{}
	}
	candidate := DefaultSettings()
	candidate.RemoteCorrectionSpeed = 4
	result := battle.applyAdmin(adminTestCommand(t, battle, 1, candidate))
	if result.code != 200 {
		t.Fatal(result)
	}
	for _, peer := range battle.sessions {
		data, err := peer.reliable.Bundle()
		if err != nil {
			t.Fatal(err)
		}
		entries, err := protocol.DecodeReliable(data)
		if err != nil {
			t.Fatal(err)
		}
		if len(entries) != 1 {
			t.Fatal("three clients not notified")
		}
		if entries[0].Type != protocol.RuntimeSettings {
			t.Fatal("wrong notification")
		}
		if binary.BigEndian.Uint32(entries[0].Payload) != 2 {
			t.Fatal("wrong revision")
		}
	}
	candidate.MaxRewindMS = 500
	candidate.RewindWarningToleranceMS = 0
	if battle.applyAdmin(adminTestCommand(t, battle, 2, candidate)).code != 200 {
		t.Fatal("server-only apply")
	}
	if battle.networkRevision != 2 {
		t.Fatal("server-only reset client")
	}
	for _, peer := range battle.sessions {
		if peer.reliable.PendingCount() != 1 {
			t.Fatal("redundant network notice")
		}
	}
	invalid := []string{
		"{}",
		`{"snapshot_interval_ticks":0,"remote_interpolation_delay_ms":100,"remote_correction_speed":2.5,"max_rewind_ms":250,"rewind_warning_tolerance_ms":100}`,
		`{"snapshot_interval_ticks":3,"remote_interpolation_delay_ms":100,"remote_correction_speed":1e999,"max_rewind_ms":250,"rewind_warning_tolerance_ms":100}`,
		`{"snapshot_interval_ticks":3,"remote_interpolation_delay_ms":100,"remote_correction_speed":null,"max_rewind_ms":250,"rewind_warning_tolerance_ms":100}`,
		`{"snapshot_interval_ticks":3,"remote_interpolation_delay_ms":100,"remote_correction_speed":2.5,"max_rewind_ms":501,"rewind_warning_tolerance_ms":100}`,
		`{"snapshot_interval_ticks":3,"remote_interpolation_delay_ms":100,"remote_correction_speed":2.5,"max_rewind_ms":250,"unknown":100}`,
		`{"snapshot_interval_ticks":3,"snapshot_interval_ticks":6,"remote_interpolation_delay_ms":100,"remote_correction_speed":2.5,"max_rewind_ms":250,"rewind_warning_tolerance_ms":100}`,
	}
	for index, raw := range invalid {
		command := adminTestCommand(t, battle, index+10, candidate)
		command.change.Settings = json.RawMessage(raw)
		if battle.applyAdmin(command).code != 400 {
			t.Fatalf("invalid settings accepted: %s", raw)
		}
		if battle.settings != candidate {
			t.Fatal("partial apply")
		}
	}
	peer := battle.sessions[2]
	for peer.reliable.PendingCount() < protocol.MaxReliableBacklog {
		if err := peer.reliable.Queue(protocol.Chat, []byte("busy")); err != nil {
			t.Fatal(err)
		}
	}
	changed := candidate
	changed.SnapshotIntervalTicks = 9
	if battle.applyAdmin(adminTestCommand(t, battle, 30, changed)).code != 503 {
		t.Fatal("backlog accepted")
	}
	if battle.settings != candidate {
		t.Fatal("backlog partial apply")
	}
}

func TestAdminHTTPGuardsAndRoundTrip(t *testing.T) {
	battle, _, _ := testServer(t)
	if _, err := battle.StartAdmin("0.0.0.0:0", strings.Repeat("a", 64)); err == nil {
		t.Fatal("external bind")
	}
	if _, err := battle.StartAdmin("localhost:0", strings.Repeat("a", 64)); err == nil {
		t.Fatal("DNS bind")
	}
	if _, err := battle.StartAdmin("127.0.0.1:0", ""); err == nil {
		t.Fatal("no token")
	}
	admin, err := battle.StartAdmin("127.0.0.1:0", strings.Repeat("a", 64))
	if err != nil {
		t.Fatal(err)
	}
	defer admin.Close()
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	go func() { done <- battle.Run(ctx, battle.connection) }()
	defer func() {
		cancel()
		if err := <-done; err != nil {
			t.Error(err)
		}
	}()
	client := &http.Client{Transport: &http.Transport{Proxy: nil}, Timeout: 3 * time.Second}
	defer client.CloseIdleConnections()
	call := func(method, path, body string) (*http.Response, []byte) {
		request, _ := http.NewRequest(method, "http://"+admin.Address()+path, strings.NewReader(body))
		request.Header.Set("Authorization", "Bearer "+strings.Repeat("a", 64))
		request.Header.Set("Content-Type", "application/json")
		response, err := client.Do(request)
		if err != nil {
			t.Fatal(err)
		}
		data, err := io.ReadAll(response.Body)
		response.Body.Close()
		if err != nil {
			t.Fatal(err)
		}
		return response, data
	}
	response, data := call("GET", "/v1/state", "")
	if response.StatusCode != 200 {
		t.Fatal(string(data))
	}
	var state adminState
	if err = json.Unmarshal(data, &state); err != nil {
		t.Fatal(err)
	}
	change := adminChange{RequestID: strings.Repeat("c", 32), InstanceID: state.InstanceID, ExpectedRevision: state.Revision, Settings: json.RawMessage(`{"snapshot_interval_ticks":6,"remote_interpolation_delay_ms":49,"remote_correction_speed":1.25,"max_rewind_ms":125,"rewind_warning_tolerance_ms":60}`)}
	body, _ := json.Marshal(change)
	response, data = call("POST", "/v1/settings", string(body))
	if response.StatusCode != 200 {
		t.Fatal(string(data))
	}
	var applied adminReply
	if err = json.Unmarshal(data, &applied); err != nil {
		t.Fatal(err)
	}
	if applied.State.Settings.SnapshotIntervalTicks != 6 {
		t.Fatal("HTTP value not applied")
	}
	response, replay := call("GET", "/v1/requests/"+change.RequestID, "")
	if response.StatusCode != 200 {
		t.Fatal(string(replay))
	}
	if !bytes.Equal(data, replay) {
		t.Fatal("request result changed")
	}
	// GUI接続を切ってもUDPゲームループが継続し、別接続から実値を読み直せる。
	client.CloseIdleConnections()
	response, data = call("GET", "/v1/state", "")
	if response.StatusCode != 200 {
		t.Fatal(string(data))
	}
	for _, test := range []struct {
		host, origin, auth, path, method, body string
		status                                 int
	}{
		{"evil.example", "", "Bearer " + strings.Repeat("a", 64), "/v1/state", "GET", "", 403},
		{admin.Address(), "http://evil.example", "Bearer " + strings.Repeat("a", 64), "/v1/state", "GET", "", 403},
		{admin.Address(), "", "Bearer bad", "/v1/state", "GET", "", 401},
		{admin.Address(), "", "Bearer " + strings.Repeat("a", 64), "/v1/state?token=x", "GET", "", 400},
		{admin.Address(), "", "Bearer " + strings.Repeat("a", 64), "/v1/settings", "POST", strings.Repeat("x", 4097), 413},
		{admin.Address(), "", "Bearer " + strings.Repeat("a", 64), "/v1/settings", "POST", `{"request_id":"a","request_id":"b"}`, 400},
	} {
		request := httptest.NewRequest(test.method, "http://"+admin.Address()+test.path, strings.NewReader(test.body))
		request.Host = test.host
		request.RemoteAddr = "127.0.0.1:12345"
		request.Header.Set("Origin", test.origin)
		request.Header.Set("Authorization", test.auth)
		request.Header.Set("Content-Type", "application/json")
		recorder := httptest.NewRecorder()
		admin.handle(recorder, request)
		if recorder.Code != test.status {
			t.Fatalf("guard got %d want %d", recorder.Code, test.status)
		}
	}
}
