// 管理画面向けのチャット履歴のページ取得を検証するテスト。

package lobby

import (
	"context"
	"fmt"
	"io"
	"net"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"sync"
	"testing"
)

type countingChatReader struct {
	io.ReaderAt
	bytes int
}

func (r *countingChatReader) ReadAt(b []byte, offset int64) (int, error) {
	n, err := r.ReaderAt.ReadAt(b, offset)
	r.bytes += n
	return n, err
}

// TestChatPagingAndBoundedReadsは全履歴の境界・同時追記・位置索引で読む量が全体サイズに比例しないことを確認する。
func TestChatPagingAndBoundedReads(t *testing.T) {
	store := OpenTCPChatTestStore(t, filepath.Join(t.TempDir(), "chat.jsonl"))
	for i := 1; i <= 400; i++ {
		if _, err := store.Append(TCPChatTestRecord(i)); err != nil {
			t.Fatal(err)
		}
	}
	counter := &countingChatReader{ReaderAt: store.reader}
	store.reader = counter
	page, err := store.ReadPage(context.Background(), "", 200)
	if err != nil || len(page.Messages) != 200 || !page.HasMore {
		t.Fatal("first page")
	}
	next, err := store.ReadPage(context.Background(), page.NextAfter, 200)
	if err != nil || len(next.Messages) != 200 || next.HasMore || next.Messages[0].MessageID != fmt.Sprintf("%032x", 201) {
		t.Fatal("second page")
	}
	counter.bytes = 0
	end, err := store.ReadPage(context.Background(), fmt.Sprintf("%032x", 399), 2)
	if err != nil || len(end.Messages) != 1 || counter.bytes > 8193 {
		t.Fatal("read was not bounded")
	}
	for _, limit := range []int{0, 201} {
		if _, err := store.ReadPage(context.Background(), "", limit); err == nil {
			t.Fatal("limit")
		}
	}
	if _, err := store.ReadPage(context.Background(), strings.Repeat("f", 32), 2); err == nil {
		t.Fatal("unknown cursor")
	}
	var wg sync.WaitGroup
	wg.Add(1)
	go func() {
		defer wg.Done()
		for i := 401; i <= 420; i++ {
			store.Append(TCPChatTestRecord(i))
		}
	}()
	for i := 0; i < 20; i++ {
		if _, err := store.ReadPage(context.Background(), next.NextAfter, 200); err != nil {
			t.Error(err)
		}
	}
	wg.Wait()
	last, err := store.ReadPage(context.Background(), next.NextAfter, 200)
	if err != nil || len(last.Messages) != 20 {
		t.Fatal("append position changed")
	}
	store.mutex.Lock()
	store.maximumArchiveBytes = store.archiveByteCount
	store.mutex.Unlock()
	last, _ = store.ReadPage(context.Background(), last.NextAfter, 200)
	if !last.Warning {
		t.Fatal("capacity warning")
	}
}

// TestChatPageAccessChecksは管理者限定・クエリ厳格検証・ページJSONを確認する。
func TestChatPageAccessChecks(t *testing.T) {
	store := OpenTCPChatTestStore(t, filepath.Join(t.TempDir(), "chat.jsonl"))
	store.Append(TCPChatTestRecord(1))
	listener, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	a := &AdminEndpoint{lobby: &Lobby{chatStore: store}, listener: listener, token: strings.Repeat("a", 64), slots: make(chan struct{}, 8)}
	for _, test := range []struct {
		path, remote, token, origin string
		code                        int
	}{
		{"/v1/chat?limit=1", "127.0.0.1:1", a.token, "", 200},
		{"/v1/chat?limit=201", "127.0.0.1:1", a.token, "", 400},
		{"/v1/chat?limit=1&limit=2", "127.0.0.1:1", a.token, "", 400},
		{"/v1/chat?offset=1", "127.0.0.1:1", a.token, "", 400},
		{"/v1/chat?after=bad", "127.0.0.1:1", a.token, "", 400},
		{"/v1/chat", "127.0.0.1:1", "", "", 401},
		{"/v1/chat", "192.0.2.1:1", a.token, "", 403},
		{"/v1/chat", "127.0.0.1:1", a.token, "null", 403},
	} {
		request := httptest.NewRequest("GET", test.path, nil)
		request.Host = a.Address()
		request.RemoteAddr = test.remote
		request.Header.Set("Authorization", "Bearer "+test.token)
		if test.origin != "" {
			request.Header.Set("Origin", test.origin)
		}
		response := httptest.NewRecorder()
		a.handle(response, request)
		if response.Code != test.code {
			t.Fatalf("status %d want %d", response.Code, test.code)
		}
		if strings.Contains(response.Body.String(), "address") {
			t.Fatal("IP added")
		}
	}
}
