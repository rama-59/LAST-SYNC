// 管理画面向けのチャット履歴のページ取得を担当するファイル。

package lobby

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"net/url"
	"strconv"
	"time"
)

// ChatPage は管理 API が返すチャット履歴の1ページ。
type ChatPage struct {
	Messages     []TCPChatRecord `json:"messages"`      // このページのチャット記録。
	NextAfter    string          `json:"next_after"`    // 次のページを取るときに after へ渡す MessageID。
	HasMore      bool            `json:"has_more"`      // 続きのページがあるなら true。
	Bytes        int64           `json:"bytes"`         // チャット保存ファイルの現在のサイズ（byte）。
	MaximumBytes int64           `json:"maximum_bytes"` // チャット保存ファイルの上限サイズ（byte）。
	Warning      bool            `json:"warning"`       // 保存ファイルが上限の90%以上に達したなら true。
}

// ReadPageは保存済み境界内を同じ排他・同じハンドルから逐次読み、writerの位置を変更しない。
func (s *TCPChatStore) ReadPage(ctx context.Context, after string, limit int) (ChatPage, error) {
	page := ChatPage{Messages: []TCPChatRecord{}, NextAfter: after}
	if limit < 1 || limit > 200 || after != "" && !hexToken(after, 32) {
		return page, errors.New("invalid chat page")
	}
	s.mutex.Lock()
	defer s.mutex.Unlock()
	if s.isClosed || s.isQuarantined || s.reader == nil {
		return page, errors.New("chat archive unavailable")
	}
	page.Bytes = s.archiveByteCount
	page.MaximumBytes = s.maximumArchiveBytes
	page.Warning = page.Bytes >= page.MaximumBytes*9/10
	offset := int64(0)
	if after != "" {
		index, ok := s.recordDigests[after]
		if !ok {
			return page, errors.New("chat cursor not found")
		}
		offset = index.NextOffset
	}
	reader := bufio.NewReaderSize(io.NewSectionReader(s.reader, offset, s.archiveByteCount-offset), TCP_CHAT_MAX_RECORD_BYTES+1)
	for {
		if err := ctx.Err(); err != nil {
			return ChatPage{}, err
		}
		line, err := reader.ReadSlice('\n')
		if err == io.EOF && len(line) == 0 {
			return page, nil
		}
		if err != nil || len(line) > TCP_CHAT_MAX_RECORD_BYTES {
			return ChatPage{}, errors.New("invalid chat archive page")
		}
		offset += int64(len(line))
		record, err := decodeTCPChatRecord(line)
		if err != nil {
			return ChatPage{}, err
		}
		index, ok := s.recordDigests[record.MessageID]
		if !ok || index.Digest != tcpChatPayloadDigest(record) {
			return ChatPage{}, errors.New("chat archive changed")
		}
		// 過去の同一ID完全行が重複していても、最初の保存済み位置だけを返す。
		if index.NextOffset != offset {
			continue
		}
		if len(page.Messages) == limit {
			page.HasMore = true
			return page, nil
		}
		page.Messages = append(page.Messages, record)
		page.NextAfter = record.MessageID
	}
}

// handleChatPageは管理認証後だけ呼ばれ、許可した二つのクエリ以外を拒否する。
func (a *AdminEndpoint) handleChatPage(w http.ResponseWriter, r *http.Request) bool {
	if r.URL.Path != "/v1/chat" {
		return false // チャット履歴のパスではないので、ほかの処理に任せる。
	}
	if r.Method != "GET" {
		adminFailure(w, 405, "GET required")
		return true
	}
	if len(r.URL.RawQuery) > 128 {
		adminFailure(w, 400, "query too long")
		return true
	}
	values, err := url.ParseQuery(r.URL.RawQuery)
	if err != nil {
		adminFailure(w, 400, "invalid query")
		return true
	}
	for key, value := range values {
		if (key != "after" && key != "limit") || len(value) != 1 {
			adminFailure(w, 400, "invalid query")
			return true
		}
	}
	after := values.Get("after")
	limit := 200
	if raw, ok := values["limit"]; ok {
		limit, err = strconv.Atoi(raw[0])
		if err != nil || strconv.Itoa(limit) != raw[0] {
			adminFailure(w, 400, "invalid limit")
			return true
		}
	}
	if limit < 1 || limit > 200 || after != "" && !hexToken(after, 32) {
		adminFailure(w, 400, "invalid page")
		return true
	}
	a.lobby.mu.Lock()
	store := a.lobby.chatStore
	a.lobby.mu.Unlock()
	if store == nil {
		adminFailure(w, 503, "chat archive unavailable")
		return true
	}
	ctx, cancel := context.WithTimeout(r.Context(), 2*time.Second)
	defer cancel()
	page, err := store.ReadPage(ctx, after, limit)
	if err != nil {
		adminFailure(w, 409, "chat page unavailable; refresh cursor or inspect archive")
		return true
	}
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	json.NewEncoder(w).Encode(page)
	return true
}
