// ロビーの HTTP ハンドラーと待受設定の検証を担当するファイル。

// 既存のHTTPクライアント向け窓口。Bearerトークンを検査し、各URLの操作をLobbyへ渡す。
package lobby

import (
	"errors"
	"fmt"
	"net"
	"net/http"
	"strings"
)

// HandlerはHTTPのメソッド・認証を確認してロビー操作へ振り分ける。応答には秘密値が含まれ得るためキャッシュを禁止する。
func (l *Lobby) Handler() http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/plain; charset=utf-8")
		w.Header().Set("Cache-Control", "no-store")
		w.Header().Set("X-Content-Type-Options", "nosniff")
		// トークンをURLへ載せる利用を受け付けず、アクセスログなどへ秘密値が残る経路を避ける。
		if r.URL.RawQuery != "" {
			http.Error(w, "query parameters are not accepted", http.StatusBadRequest)
			return
		}
		// この窓口はネイティブクライアント向けで、ブラウザーOrigin付きの要求は受け付けない。
		if r.Header.Get("Origin") != "" {
			http.Error(w, "browser origins are not accepted", http.StatusForbidden)
			return
		}
		expected := http.MethodPost
		if r.URL.Path == "/state" {
			expected = http.MethodGet
		}
		if r.Method != expected {
			w.Header().Set("Allow", expected)
			http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
			return
		}
		if r.URL.Path == "/session" {
			token, err := l.NewSession()
			if err != nil {
				http.Error(w, "session unavailable", http.StatusServiceUnavailable)
				return
			}
			fmt.Fprintln(w, token)
			return
		}
		// 認証前に許可する操作はセッション作成だけ。それ以外はBearerの形式を確認してから操作する。
		auth := r.Header.Get("Authorization")
		if !strings.HasPrefix(auth, "Bearer ") || !hexToken(strings.TrimPrefix(auth, "Bearer "), 64) {
			http.Error(w, "unauthorized", http.StatusUnauthorized)
			return
		}
		token := strings.TrimPrefix(auth, "Bearer ")
		var err error
		response := "OK"
		switch r.URL.Path {
		case "/state":
			response, err = l.State(token)
		case "/ready":
			err = l.Ready(token)
		case "/cancel":
			err = l.Cancel(token)
		case "/rejoin":
			err = l.Rejoin(token)
		case "/leave":
			err = l.Leave(token)
		default:
			http.NotFound(w, r)
			return
		}
		// 無効なセッションは401、現在の状態では実行できない操作は409として呼び出し側へ伝える。
		if err != nil {
			code := http.StatusConflict
			if errors.Is(err, ErrSession) {
				code = http.StatusUnauthorized
			}
			http.Error(w, err.Error(), code)
			return
		}
		fmt.Fprintln(w, response)
	})
}

// ValidateListenは非ループバックの平文待受を拒否する。DNSの再解決やlocalhostの曖昧さを避け、
// 平文を許可するのはIPリテラルのループバックだけとする。
func ValidateListen(address, cert, key string) error {
	host, _, err := net.SplitHostPort(address)
	if err != nil {
		return errors.New("listen address must be host:port")
	}
	if (cert == "") != (key == "") {
		return errors.New("both TLS certificate and key are required")
	}
	ip := net.ParseIP(host)
	if (ip == nil || !ip.IsLoopback()) && cert == "" {
		return errors.New("non-loopback listener requires TLS certificate and key")
	}
	return nil
}
