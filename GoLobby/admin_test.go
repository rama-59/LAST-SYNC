// 管理用 HTTP API の認証、起動、終了とリクエストの振り分けを検証するテスト。

package lobby

import (
	"context"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

type testAdminWorker struct{ calls int }

func (w *testAdminWorker) Endpoint() (string, int)                           { return "127.0.0.1", 54000 }
func (w *testAdminWorker) Admit(context.Context, string, string, bool) error { return nil }
func (w *testAdminWorker) Revoke(context.Context, string) error              { return nil }
func (w *testAdminWorker) Admin(_ context.Context, method, path string, body []byte) (int, []byte, error) {
	w.calls++
	return 200, []byte(`{"instance_id":"test"}`), nil
}
func TestHostAdminAuthenticationAndRouting(t *testing.T) {
	worker := &testAdminWorker{}
	l := &Lobby{matches: map[string]*match{"match-1": {worker: worker}}}
	listener, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	a := &AdminEndpoint{listener: listener, lobby: l, token: strings.Repeat("a", 64), slots: make(chan struct{}, 8)}
	for _, test := range []struct {
		remote, token, origin, path, method string
		code                                int
	}{
		{"127.0.0.1:1234", "", "", "/v1/state", "GET", 401},
		{"192.0.2.1:1234", a.token, "", "/v1/state", "GET", 403},
		{"127.0.0.1:1234", a.token, "https://example.invalid", "/v1/state", "GET", 403},
		{"127.0.0.1:1234", a.token, "", "/v1/state?x=1", "GET", 400},
		{"127.0.0.1:1234", a.token, "", "/v1/state", "POST", 405},
		{"127.0.0.1:1234", a.token, "", "/v1/state", "GET", 200},
		{"127.0.0.1:1234", "", "", "/v1/kick", "POST", 401},
		{"192.0.2.1:1234", a.token, "", "/v1/match/cancel", "POST", 403},
		{"127.0.0.1:1234", a.token, "https://example.invalid", "/v1/kick", "POST", 403},
		{"127.0.0.1:1234", "", "", "/v1/roster", "GET", 401},
		{"127.0.0.1:1234", "", "", "/v1/operations/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "GET", 401},
	} {
		r := httptest.NewRequest(test.method, test.path, nil)
		r.Host = a.Address()
		r.RemoteAddr = test.remote
		r.Header.Set("Authorization", "Bearer "+test.token)
		if test.origin != "" {
			r.Header.Set("Origin", test.origin)
		}
		w := httptest.NewRecorder()
		a.handle(w, r)
		if w.Code != test.code {
			t.Fatalf("status %d want %d", w.Code, test.code)
		}
	}
	if worker.calls != 1 {
		t.Fatal("untrusted request reached worker")
	}
	l.matches["match-2"] = &match{worker: worker}
	r := httptest.NewRequest("GET", "/v1/state", nil)
	r.Host = a.Address()
	r.RemoteAddr = "127.0.0.1:1234"
	r.Header.Set("Authorization", "Bearer "+a.token)
	w := httptest.NewRecorder()
	a.handle(w, r)
	if w.Code != 409 {
		t.Fatal("ambiguous target accepted")
	}
	r.Header.Set("X-HK-Match", "match-2")
	w = httptest.NewRecorder()
	a.handle(w, r)
	if w.Code != 200 {
		t.Fatal("explicit target failed")
	}
	if _, err := l.StartAdmin("0.0.0.0:0", a.token); err == nil {
		t.Fatal("public bind accepted")
	}
	endpoint, err := l.StartAdmin("127.0.0.1:0", a.token)
	if err != nil {
		t.Fatal(err)
	}
	defer endpoint.Close()
	request, _ := http.NewRequest("GET", "http://"+endpoint.Address()+"/v1/state", nil)
	request.Header.Set("Authorization", "Bearer "+a.token)
	request.Header.Set("X-HK-Match", "match-1")
	response, err := http.DefaultClient.Do(request)
	if err != nil {
		t.Fatal(err)
	}
	defer response.Body.Close()
	io.Copy(io.Discard, response.Body)
	if response.StatusCode != 200 {
		t.Fatal("live host endpoint")
	}
}
