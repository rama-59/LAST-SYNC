// ワーカープロセスとの管理コマンド通信を担当するファイル。

package lobby

import (
	"context"
	"crypto/rand"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"strconv"
	"strings"
)

// workerAdminReply はワーカーの管理 API の応答。
type workerAdminReply struct {
	code int    // HTTP ステータスコード。
	body []byte // 応答本文。
}

// GoBattleの制御入力と揃える。改行を除き、base64本文8192 byteと既存ヘッダー45 byte。
const workerControlMaxLine = 8192 + len("lobby-admin ") + 32 + 1

// Adminは既存のSSH標準入力を使う。HTTPや管理トークンをVMへ公開しない。
// 各応答はランダムIDに対応し、タイムアウト後の遅延応答を次の要求へ流用しない。
func (w *processWorker) Admin(ctx context.Context, method, path string, body []byte) (int, []byte, error) {
	w.mu.Lock()
	matchID := w.match
	w.mu.Unlock()
	return w.AdminForMatch(ctx, matchID, method, path, body)
}

// AdminForMatch は試合の利用権を確認し、要求IDごとの応答を待って結果を返す。
func (w *processWorker) AdminForMatch(ctx context.Context, matchID, method, path string, body []byte) (int, []byte, error) {
	// RESET・次試合のPREPAREと直列化し、古い画面から別試合を操作させない。
	if !w.adminLeaseMu.LockContext(ctx) {
		return 0, nil, ctx.Err()
	}
	defer w.adminLeaseMu.Unlock()
	w.mu.Lock()
	isCurrent := matchID != "" && w.match == matchID
	w.mu.Unlock()
	if !isCurrent {
		return 409, []byte(`{"error":"stale match"}`), nil
	}

	if len(body) > 4096 {
		return 0, nil, errors.New("admin body too large")
	}
	random := make([]byte, 16)
	if _, err := rand.Read(random); err != nil {
		return 0, nil, err
	}
	id := hex.EncodeToString(random)
	request, _ := json.Marshal(struct {
		Method string
		Path   string
		Body   []byte
	}{method, path, body})
	line := "lobby-admin " + id + " " + base64.RawStdEncoding.EncodeToString(request)
	// 本文だけでなくパス・JSON・二重base64を含む実際の送信長を検査する。
	if len(line) > workerControlMaxLine {
		return 0, nil, errors.New("admin command line too large")
	}
	reply := make(chan workerAdminReply, 1)
	w.adminMu.Lock()
	if w.adminReplies == nil {
		w.adminReplies = make(map[string]chan workerAdminReply)
	}
	w.adminReplies[id] = reply
	w.adminMu.Unlock()
	defer func() { w.adminMu.Lock(); delete(w.adminReplies, id); w.adminMu.Unlock() }()
	if err := w.command(ctx, line, "ADMIN "+id); err != nil {
		return 0, nil, err
	}
	select {
	case result := <-reply:
		return result.code, result.body, nil
	case <-ctx.Done():
		return 0, nil, ctx.Err()
	case <-w.done:
		return 0, nil, errors.New("worker exited")
	}
}

// readAdminLine は応答形式を検証し、待機中の同じ要求IDだけへ結果を届ける。
// 遅延応答や不正な管理行を別の要求に転用しない。
func (w *processWorker) readAdminLine(line string) bool {
	if !strings.HasPrefix(line, "HKLOBBY ADMIN ") {
		return false // 管理応答の行ではないので、通常の行として処理させる。
	}
	parts := strings.Fields(line)
	if len(parts) != 5 {
		return true
	}
	if !hexToken(parts[2], 32) {
		return true
	}
	if len(parts[4]) > base64.RawStdEncoding.EncodedLen(adminMonitorMaxBytes) {
		return true
	}
	code, err := strconv.Atoi(parts[3])
	if err != nil {
		return true
	}
	if code < 200 || code > 599 {
		return true
	}
	body, err := base64.RawStdEncoding.DecodeString(parts[4])
	if err != nil {
		return true
	}
	if len(body) > adminMonitorMaxBytes || !json.Valid(body) {
		return true
	}
	w.adminMu.Lock()
	reply := w.adminReplies[parts[2]]
	if reply != nil {
		select {
		case reply <- workerAdminReply{code, body}:
		default:
		}
	}
	w.adminMu.Unlock()
	if reply != nil {
		w.acknowledge("ADMIN " + parts[2])
	}
	return true
}
