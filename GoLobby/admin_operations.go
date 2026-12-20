// 管理操作の受付、実行と監査記録を担当するファイル。

package lobby

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"
)

// adminAuditLimit は監査ファイルの最大サイズ（byte）。
const adminAuditLimit = 16 * 1024 * 1024

// adminOperationLimit は保持できる管理操作の記録件数の上限。
const adminOperationLimit = 4096

// controlRequest は管理操作（VM 操作・プレイヤー退出など）の要求。
type controlRequest struct {
	VMID       string  `json:"vm_id"`             // 対象の VM ID。
	RequestID  string  `json:"request_id"`        // 要求ID（再送の重複実行を防ぐ）。
	InstanceID string  `json:"lobby_instance_id"` // 宛先ロビーのインスタンスID。
	MatchID    *string `json:"match_id"`          // 対象の試合ID（指定時のみ一致を確認する）。
	PlayerID   string  `json:"player_id"`         // 対象のプレイヤーID。
	Reason     string  `json:"reason"`            // 操作の理由（監査用）。
}

// controlResult は管理操作の結果。
type controlResult struct {
	RequestID string `json:"request_id"`      // 対応する要求ID。
	Status    string `json:"status"`          // 結果の状態。
	Error     string `json:"error,omitempty"` // 失敗時のエラーメッセージ。
}

// auditRecord は監査ファイルの1行（管理操作1件）。
type auditRecord struct {
	Time      int64          `json:"unix_seconds"` // 記録時刻（Unix 秒）。
	Operation string         `json:"operation"`    // 操作名。
	Request   controlRequest `json:"request"`      // 要求内容。
	Result    controlResult  `json:"result"`       // 結果。
}

// adminOperations は監査ファイルと操作結果を所有する。muは記録、executeMuは外部操作の直列化に使う。
type adminOperations struct {
	pending        int                    // 実行中の操作数（上限16）。
	mu             sync.Mutex             // 記録・ファイル状態を保護する。
	executeMu      sync.Mutex             // 外部への操作を直列化する。
	wg             sync.WaitGroup         // 実行中の操作の終了待ち。
	file           *os.File               // 追記先の監査ファイル。
	bytes          int64                  // 監査ファイルの現在のサイズ（byte）。
	records        map[string]auditRecord // 要求ID→監査記録。
	closed, failed bool                   // closed: Close 済み、failed: 書き込み失敗で以後の操作を止めている。
	instance       string                 // このロビーのインスタンスID。
	lobby          *Lobby                 // 操作対象のロビー。
}

// openAdminOperationsは追記監査を排他所有し、再起動前の未確定操作を再実行せずunknownとして保持する。
func openAdminOperations(l *Lobby, path string) (*adminOperations, error) {
	f, err := os.OpenFile(path, os.O_CREATE|os.O_RDWR, 0600)
	if err != nil {
		return nil, err
	}
	valid := false
	defer func() {
		if !valid {
			f.Close()
		}
	}()
	if err = lockTCPChatFile(f); err != nil {
		return nil, err
	}
	if err = f.Chmod(0600); err != nil {
		return nil, err
	}
	info, err := f.Stat()
	if err != nil || info.Size() > adminAuditLimit {
		return nil, errors.New("audit size limit")
	}
	instance, err := secret(16)
	if err != nil {
		return nil, err
	}
	a := &adminOperations{file: f, bytes: info.Size(), records: map[string]auditRecord{}, instance: instance, lobby: l}
	reader := bufio.NewReaderSize(f, 8192)
	for {
		line, err := reader.ReadSlice('\n')
		if err == io.EOF && len(line) == 0 {
			break
		}
		if err != nil {
			return nil, errors.New("incomplete audit; manual recovery required")
		}
		var record auditRecord
		decoder := json.NewDecoder(bytes.NewReader(line))
		decoder.DisallowUnknownFields()
		if decoder.Decode(&record) != nil || decoder.Decode(new(any)) != io.EOF || !hexToken(record.Request.RequestID, 32) || record.Request.RequestID != record.Result.RequestID || len(a.records) >= adminOperationLimit && a.records[record.Request.RequestID].Time == 0 {
			return nil, errors.New("invalid audit")
		}
		if record.Result.Status == "pending" {
			record.Result.Status = "unknown"
			record.Result.Error = "process ended before result was recorded"
		}
		a.records[record.Request.RequestID] = record
	}
	if _, err = f.Seek(0, io.SeekEnd); err != nil {
		return nil, err
	}
	if err = f.Sync(); err != nil {
		return nil, err
	}
	if err = syncTCPChatDirectory(filepath.Dir(path)); err != nil {
		return nil, err
	}
	valid = true
	return a, nil
}

// closeは受付を止め、所有する操作の結果保存が完了してから監査を閉じる。
func (a *adminOperations) close() {
	a.mu.Lock()
	a.closed = true
	a.mu.Unlock()
	a.wg.Wait()
	a.file.Close()
}

// appendLockedは上限内の完全行を同期する。部分書込みを自動修復・削除しない。
func (a *adminOperations) appendLocked(record auditRecord) bool {
	data, err := json.Marshal(record)
	if err != nil {
		return false // 記録を JSON にできない。
	}
	data = append(data, '\n')
	if a.failed || a.bytes+int64(len(data)) > adminAuditLimit {
		return false // 以前に書き込み失敗している、または監査ファイルが上限に達する。
	}
	n, err := a.file.Write(data)
	a.bytes += int64(n)
	if err != nil || n != len(data) || a.file.Sync() != nil {
		a.failed = true
		return false // 書き込みまたは同期に失敗した。以後の記録も止める。
	}
	return true
}

// submitは同一ID/同一内容を照会扱いにし、監査の受付記録が同期されるまで副作用を起こさない。
func (a *adminOperations) submit(operation string, request controlRequest) (controlResult, int) {
	a.mu.Lock()
	defer a.mu.Unlock()
	if old, ok := a.records[request.RequestID]; ok {
		first, _ := json.Marshal(old.Request)
		next, _ := json.Marshal(request)
		if old.Operation != operation || !bytes.Equal(first, next) {
			return controlResult{Error: "request_id conflict"}, 409
		}
		return old.Result, 200
	}
	if a.closed || a.failed || len(a.records) >= adminOperationLimit || a.pending >= 16 {
		return controlResult{RequestID: request.RequestID, Status: "rejected", Error: "audit unavailable or operation history full"}, 503
	}
	if request.InstanceID != a.instance {
		return controlResult{Error: "lobby instance changed"}, 409
	}
	record := auditRecord{Time: time.Now().Unix(), Operation: operation, Request: request, Result: controlResult{RequestID: request.RequestID, Status: "pending"}}
	// 各受付に完了行の領域も予約し、容量末尾で副作用だけが発生しないようにする。
	if a.bytes+int64(8192*(2+a.pending)) > adminAuditLimit {
		return controlResult{RequestID: request.RequestID, Status: "rejected", Error: "audit capacity warning; archive manually"}, 503
	}
	if !a.appendLocked(record) {
		return controlResult{RequestID: request.RequestID, Status: "rejected", Error: "audit unavailable"}, 503
	}
	a.records[request.RequestID] = record
	a.pending++
	a.wg.Add(1)
	go func() {
		defer a.wg.Done()
		// 管理操作同士の副作用が重ならないようにし、受付記録はロックを分けて参照可能にする。
		a.executeMu.Lock()
		defer a.executeMu.Unlock()
		result := a.lobby.executeControl(operation, request)
		a.mu.Lock()
		defer a.mu.Unlock()
		record.Time = time.Now().Unix()
		record.Result = result
		if !a.appendLocked(record) {
			record.Result.Status = "unknown"
			record.Result.Error = "audit result could not be synchronized"
		}
		a.records[request.RequestID] = record
		a.pending--
	}()
	return record.Result, 202
}

// executeControlは既存の予約取消とRESETへ接続する。試合ID照合と参加権失効を同じ所有mutexで行う。
func (l *Lobby) executeControl(operation string, r controlRequest) controlResult {
	result := controlResult{RequestID: r.RequestID, Status: "rejected", Error: "target changed; refresh roster"}
	l.mu.Lock()
	if l.closed {
		l.mu.Unlock()
		return result
	}
	if operation == "cancel" {
		m := l.matches[*r.MatchID]
		if m == nil || r.VMID != l.matchVMIDLocked(m) {
			l.mu.Unlock()
			return result
		}
		worker := m.worker
		m.worker = nil // RESETの完了をこの操作の結果へ反映するため、ここで所有権を引き取る。
		l.finishLocked(m, "idle", "管理者が試合を中止しました。")
		l.notifyTCPLocked()
		l.mu.Unlock()
		if worker != nil {
			if l.traffic != nil {
				captureCtx, captureCancel := context.WithTimeout(context.Background(), 7*time.Second)
				l.traffic.beforeRelease(captureCtx, *r.MatchID)
				captureCancel()
			}
			ctx, cancel := context.WithTimeout(context.Background(), l.cfg.CommandTimeout)
			err := l.provider.Release(ctx, worker)
			cancel()
			if err != nil {
				return controlResult{RequestID: r.RequestID, Status: "failed", Error: "match cancelled; worker reset failed"}
			}
		}
	} else {
		var s *session
		for _, candidate := range l.sessions {
			if candidate.member == r.PlayerID {
				s = candidate
				break
			}
		}
		if s == nil || s.match != *r.MatchID || r.VMID != l.matchVMIDLocked(l.matches[s.match]) {
			l.mu.Unlock()
			return result
		}
		l.removeTCPQueuedLocked(s.token)
		filtered := l.queue[:0]
		for _, token := range l.queue {
			if token != s.token {
				filtered = append(filtered, token)
			}
		}
		l.queue = filtered
		if m := l.matches[s.match]; m != nil && m.worker != nil {
			ctx, cancel := context.WithTimeout(l.ctx, l.cfg.CommandTimeout)
			err := m.worker.Revoke(ctx, s.member)
			cancel()
			if err != nil {
				// 失効を確認できなければ既存方針と同じく試合全体を閉じ、再入場を防ぐ。
				l.finishLocked(m, "idle", "管理操作で参加権を確認できませんでした。")
				result = controlResult{RequestID: r.RequestID, Status: "failed", Error: "revoke uncertain; match reset requested"}
			} else {
				delete(m.members, s.member)
				if len(m.members) == 0 && !m.started {
					l.finishLocked(m, "idle", "")
				}
			}
		} else if m != nil {
			delete(m.members, s.member)
			if len(m.members) == 0 {
				l.finishLocked(m, "idle", "")
			}
		}
		l.markTCPChangedLocked(s)
		delete(l.sessions, s.token)
		s.match = ""
		s.isTransferred = false
		peer := s.peer
		s.peer = nil
		l.dispatchLocked()
		l.notifyTCPLocked()
		l.mu.Unlock()
		if peer != nil {
			peer.Close()
		}
		if result.Status == "failed" {
			return result
		}
	}
	return controlResult{RequestID: r.RequestID, Status: "applied"}
}

// rosterは待機者を含む操作対象だけを返し、IPや認証秘密を含めない。
func (a *adminOperations) roster() any {
	type player struct {
		VMID     string `json:"vm_id"`
		PlayerID string `json:"player_id"`
		Name     string `json:"name"`
		MatchID  string `json:"match_id"`
		Phase    string `json:"phase"`
	}
	type matchRow struct {
		VMID    string `json:"vm_id"`
		MatchID string `json:"match_id"`
		Players int    `json:"players"`
		Phase   string `json:"phase"`
	}
	l := a.lobby
	l.mu.Lock()
	defer l.mu.Unlock()
	players := []player{}
	matches := []matchRow{}
	for _, s := range l.sessions {
		if s.peer != nil || s.match != "" {
			players = append(players, player{l.matchVMIDLocked(l.matches[s.match]), s.member, s.name, s.match, s.state})
		}
	}
	for id, m := range l.matches {
		phase := "waiting"
		if m.worker == nil {
			phase = "preparing"
		} else if m.started {
			phase = "running"
		}
		matches = append(matches, matchRow{l.matchVMIDLocked(m), id, active(m), phase})
	}
	sort.Slice(players, func(i, j int) bool { return players[i].PlayerID < players[j].PlayerID })
	sort.Slice(matches, func(i, j int) bool { return matches[i].MatchID < matches[j].MatchID })
	truncated := len(players) > 256 || len(matches) > 256
	if len(players) > 256 {
		players = players[:256]
	}
	if len(matches) > 256 {
		matches = matches[:256]
	}
	return map[string]any{"lobby_instance_id": a.instance, "players": players, "matches": matches, "truncated": truncated}
}

// handleControlは共通認証の後だけ呼ばれ、非同期操作と同一ID照会を提供する。
func (a *AdminEndpoint) handleControl(w http.ResponseWriter, r *http.Request) bool {
	path := r.URL.Path
	if path != "/v1/roster" && path != "/v1/kick" && path != "/v1/match/cancel" && !strings.HasPrefix(path, "/v1/operations/") {
		return false // 管理操作のパスではないので、ほかの処理に任せる。
	}
	if a.operations == nil {
		adminFailure(w, 503, "audit not configured")
		return true
	}
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	if path == "/v1/roster" {
		if r.Method != "GET" {
			adminFailure(w, 405, "GET required")
		} else {
			json.NewEncoder(w).Encode(a.operations.roster())
		}
		return true
	}
	if strings.HasPrefix(path, "/v1/operations/") {
		if r.Method != "GET" {
			adminFailure(w, 405, "GET required")
			return true
		}
		id := strings.TrimPrefix(path, "/v1/operations/")
		a.operations.mu.Lock()
		record, ok := a.operations.records[id]
		a.operations.mu.Unlock()
		if !ok {
			adminFailure(w, 404, "operation not recorded")
		} else {
			if record.Result.Status == "rejected" {
				w.WriteHeader(409)
			}
			json.NewEncoder(w).Encode(record.Result)
		}
		return true
	}
	if r.Method != "POST" {
		adminFailure(w, 405, "POST required")
		return true
	}
	if r.Header.Get("Content-Type") != "application/json" {
		adminFailure(w, 415, "application/json required")
		return true
	}
	var request controlRequest
	decoder := json.NewDecoder(http.MaxBytesReader(w, r.Body, 4096))
	decoder.DisallowUnknownFields()
	if decoder.Decode(&request) != nil || decoder.Decode(new(any)) != io.EOF || !hexToken(request.RequestID, 32) || !hexToken(request.InstanceID, 32) || request.MatchID == nil || len(*request.MatchID) > 64 || request.VMID != "" && !identifier(request.VMID) || request.Reason != "" && !ValidTCPText(request.Reason, 256) || path == "/v1/kick" && !identifier(request.PlayerID) || path == "/v1/match/cancel" && (!identifier(*request.MatchID) || request.PlayerID != "") {
		adminFailure(w, 400, "invalid operation")
		return true
	}
	operation := "kick"
	if path == "/v1/match/cancel" {
		operation = "cancel"
	}
	result, code := a.operations.submit(operation, request)
	w.WriteHeader(code)
	json.NewEncoder(w).Encode(result)
	return true
}
