// ロビー経由の管理操作を管理 API に渡す処理を担当するファイル。

package server

import (
	"bytes"
	"crypto/rand"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"net/http"
	"time"
)

// controlResponse は既存HTTPパーサーと同じ検証をSSH管理経路でも共有する。
// HTTP待受けは作らず、ゲームループ内だけで適用する。
// controlResponse は応答を捨てる http.ResponseWriter 実装。ヘッダーだけを保持する。
type controlResponse struct{ header http.Header }

// Header は応答ヘッダーを返す。
func (r *controlResponse) Header() http.Header { return r.header }

// Write は本文を捨て、書いたことにして長さを返す。
func (r *controlResponse) Write(body []byte) (int, error) { return len(body), nil }

// WriteHeader はステータスコードを捨てる。
func (r *controlResponse) WriteHeader(int) {}

// handleAdminControl はロビー経由の管理要求を検証し、HTTPと共通の解析・状態更新をゲームループ内で行う。
func (server *Server) handleAdminControl(parts []string) bool {
	if !server.managed {
		return false // ロビー管理下でなければこの経路は使えない。
	}
	if len(parts) != 3 {
		return false // 要求IDと本文の2つの引数が必要。
	}
	if !adminHex(parts[1], 32) {
		return false // 要求IDが32桁の16進でない。
	}
	if len(parts[2]) > 8192 {
		return false // 本文が長すぎる。
	}
	raw, err := base64.RawStdEncoding.DecodeString(parts[2])
	if err != nil {
		return false // 本文が base64 として読めない。
	}
	var request struct {
		Method string
		Path   string
		Body   []byte
	}
	if json.Unmarshal(raw, &request) != nil {
		return false // 本文が要求の JSON として読めない。
	}
	// HTTP待受けを使わない構成でも、要求履歴とリビジョンの所有先を用意する。
	if server.admin == nil {
		identity := make([]byte, 16)
		if _, err = rand.Read(identity); err != nil {
			return false // インスタンスIDを作るための乱数が取れない。
		}
		server.admin = &AdminEndpoint{instance: hex.EncodeToString(identity), revision: 1, results: make(map[string]adminRecord)}
	}
	r, err := http.NewRequest(request.Method, "http://127.0.0.1"+request.Path, bytes.NewReader(request.Body))
	if err != nil {
		return false // メソッドやパスから HTTP 要求を組み立てられない。
	}
	r.Header.Set("Content-Type", "application/json")
	command, result, ok := parseAdminCommand(&controlResponse{header: make(http.Header)}, r)
	if ok {
		state := server.adminState()
		result = adminResult{code: 200, reply: adminReply{State: &state}}
		switch command.operation {
		case "replay-manifest", "replay-chunk":
			result = server.replayTransfer(command)
		case "traffic-get", "traffic-start", "traffic-stop":
			result = server.trafficAdmin(command, time.Now())
		case "map-manifest", "map-chunk":
			result = server.mapTransfer(command)
		case "clients":
			monitor := server.monitorClients(time.Now())
			result = adminResult{code: 200, monitor: &monitor}
		case "apply":
			result = server.applyAdmin(command)
		case "result":
			record, exists := server.admin.results[command.id]
			if exists {
				result = record.result
			} else {
				result = adminError(404, "request result not retained; fetch current state")
			}
		}
	}
	var body []byte
	if result.replay != nil {
		body, _ = json.Marshal(result.replay)
	} else if result.transfer != nil {
		body, _ = json.Marshal(result.transfer)
	} else if ok && command.operation == "clients" {
		body, _ = json.Marshal(result.monitor)
	} else if ok && command.operation == "state" {
		body, _ = json.Marshal(result.reply.State)
	} else {
		body, _ = json.Marshal(result.reply)
	}
	server.emit("ADMIN", parts[1], result.code, base64.RawStdEncoding.EncodeToString(body))
	return true
}
