// ロビー経由の管理操作を管理 API に渡す処理を検証するテスト。

package server

import (
	"bytes"
	"encoding/base64"
	"encoding/json"
	"strings"
	"testing"
)

func TestControlAdminUsesSameRevisionAndRequestHistory(t *testing.T) {
	battle, _, _ := testServer(t)
	var output bytes.Buffer
	battle.EnableLobby(nil, &output)
	call := func(method, path string, body []byte) (int, map[string]any) {
		t.Helper()
		output.Reset()
		request, _ := json.Marshal(struct {
			Method string
			Path   string
			Body   []byte
		}{method, path, body})
		if !battle.handleControl("lobby-admin " + strings.Repeat("a", 32) + " " + base64.RawStdEncoding.EncodeToString(request)) {
			t.Fatal("control rejected")
		}
		parts := strings.Fields(output.String())
		if len(parts) != 5 || parts[1] != "ADMIN" {
			t.Fatal("bad reply envelope")
		}
		payload, err := base64.RawStdEncoding.DecodeString(parts[4])
		if err != nil {
			t.Fatal(err)
		}
		var result map[string]any
		if json.Unmarshal(payload, &result) != nil {
			t.Fatal("bad JSON")
		}
		code := 0
		for _, c := range parts[3] {
			code = code*10 + int(c-'0')
		}
		return code, result
	}
	code, state := call("GET", "/v1/state", nil)
	if code != 200 || state["revision"] != float64(1) {
		t.Fatal("state contract")
	}
	body, _ := json.Marshal(map[string]any{"request_id": strings.Repeat("b", 32), "instance_id": state["instance_id"], "expected_revision": 1, "settings": battle.settings})
	code, reply := call("POST", "/v1/settings", body)
	if code != 200 || reply["status"] != "unchanged" {
		t.Fatal("apply contract", code)
	}
	code, reply = call("GET", "/v1/requests/"+strings.Repeat("b", 32), nil)
	if code != 200 || reply["status"] != "unchanged" {
		t.Fatal("lookup contract")
	}
	if battle.admin.listener != nil {
		t.Fatal("control opened HTTP listener")
	}
}
