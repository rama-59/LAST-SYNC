package webcontrol

import (
	"net/http"
	"testing"
)

// TestActivityOperatorOnly はチャット本文を含むログの閲覧権限と転送パスの検査を確認する。
func TestActivityOperatorOnly(t *testing.T) {
	s := fixture(t, func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/v1/activity/32" || r.Method != "GET" {
			t.Error("unexpected upstream", r.URL)
		}
		writeJSON(w, 200, map[string]string{"text": "operator only"})
	})
	viewer, _ := login(t, s, s.cfg.ViewerToken)
	operator, _ := login(t, s, s.cfg.OperatorToken)
	for _, c := range []struct {
		cookie *http.Cookie
		path   string
		code   int
	}{
		{nil, "32", 401}, {viewer, "32", 403}, {operator, "32", 200}, {operator, "-1", 404}, {operator, "1/2", 404}, {operator, "9007199254740992", 404},
	} {
		w := serve(s, request(s, "GET", "/api/activity/"+c.path, "", c.cookie, ""))
		if w.Code != c.code {
			t.Errorf("%s: %d, expected %d", c.path, w.Code, c.code)
		}
	}
}
