package webcontrol

import (
	"net/http"
	"strings"
	"sync/atomic"
	"testing"
)

func TestCaptureAuthorizationValidationAndFixedDownloads(t *testing.T) {
	var forwarded atomic.Int32
	id := strings.Repeat("1", 32)
	s := fixture(t, func(w http.ResponseWriter, r *http.Request) {
		forwarded.Add(1)
		if r.Header.Get("Authorization") != "Bearer "+strings.Repeat("a", 64) || r.Header.Get("Origin") != "" || r.URL.RawQuery != "" {
			t.Error("unsafe upstream headers")
		}
		if strings.HasSuffix(r.URL.Path, "/download/csv") {
			w.Header().Set("Content-Type", "text/csv; charset=utf-8")
			w.Write([]byte("record_kind,capture_id\nsummary," + id + "\n"))
			return
		}
		writeJSON(w, 200, map[string]any{"captures": []any{}})
	})
	operator, csrf := login(t, s, s.cfg.OperatorToken)
	viewer, vcsrf := login(t, s, s.cfg.ViewerToken)
	body := `{"capture_id":"` + id + `","vm_id":"vm-1","match_id":"match-1","duration_seconds":30,"max_events":512}`
	for _, test := range []struct {
		method, path, body string
		cookie             *http.Cookie
		csrf               string
		code               int
	}{
		{"GET", "/api/captures", "", nil, "", 401},
		{"GET", "/api/captures/" + id + "/download/csv", "", nil, "", 401},
		{"POST", "/api/captures/start", body, viewer, vcsrf, 403},
		{"POST", "/api/captures/stop", `{"capture_id":"` + id + `"}`, viewer, vcsrf, 403},
		{"POST", "/api/captures/start", body, operator, "bad", 403},
		{"POST", "/api/captures/start", strings.Replace(body, `"max_events":512`, `"max_events":513`, 1), operator, csrf, 400},
		{"POST", "/api/captures/start", strings.Replace(body, `"duration_seconds":30`, `"duration_seconds":301`, 1), operator, csrf, 400},
		{"POST", "/api/captures/start", strings.Replace(body, `"max_events":512`, `"max_events":512,"command":"sh"`, 1), operator, csrf, 400},
		{"POST", "/api/captures/start", strings.Replace(body, `"max_events":512`, `"max_events":512,"max_events":1`, 1), operator, csrf, 400},
		{"GET", "/api/captures/" + id + "/download/../../etc/passwd", "", operator, csrf, 404},
		{"GET", "/api/captures/" + id + "/download/csv?path=/etc/passwd", "", operator, csrf, 400},
		{"POST", "/api/captures/" + id + "/download/csv", `{}`, operator, csrf, 404},
	} {
		if out := serve(s, request(s, test.method, test.path, test.body, test.cookie, test.csrf)); out.Code != test.code {
			t.Fatal(test.path, out.Code, out.Body.String())
		}
	}
	if forwarded.Load() != 0 {
		t.Fatal("rejected request forwarded")
	}
	if serve(s, request(s, "POST", "/api/captures/start", body, operator, csrf)).Code != 200 {
		t.Fatal("valid start")
	}
	for _, format := range []string{"json", "csv"} {
		out := serve(s, request(s, "GET", "/api/captures/"+id+"/download/"+format, "", viewer, vcsrf))
		if out.Code != 200 || out.Header().Get("Cache-Control") != "no-store" || !strings.Contains(out.Header().Get("Content-Disposition"), "traffic-"+id+"."+format) {
			t.Fatal("viewer download", out.Code, out.Body.String())
		}
	}
	r := request(s, "GET", "/api/captures/"+id+"/download/csv", "", viewer, vcsrf)
	r.Header.Set("Origin", "https://evil.invalid")
	if serve(s, r).Code != 403 {
		t.Fatal("cross-origin download")
	}
}
func TestCaptureDownloadRejectsOversizeRedirectAndWrongFormat(t *testing.T) {
	for _, mode := range []string{"large", "redirect", "format", "format suffix", "invalid json", "running"} {
		t.Run(mode, func(t *testing.T) {
			s := fixture(t, func(w http.ResponseWriter, r *http.Request) {
				switch mode {
				case "large":
					w.Header().Set("Content-Type", "text/csv")
					w.Write([]byte(strings.Repeat("x", captureDownloadLimit+1)))
				case "redirect":
					w.Header().Set("Location", "http://example.invalid/private")
					w.WriteHeader(302)
				case "format":
					w.Header().Set("Content-Type", "text/html")
					w.Write([]byte("<script>bad</script>"))
				case "format suffix":
					w.Header().Set("Content-Type", "text/csvevil")
					w.Write([]byte("bad"))
				case "invalid json":
					w.Header().Set("Content-Type", "application/json")
					w.Write([]byte("not json"))
				case "running":
					writeJSON(w, 409, map[string]string{"error": "running"})
				}
			})
			cookie, csrf := login(t, s, s.cfg.ViewerToken)
			format := "csv"
			if mode == "invalid json" {
				format = "json"
			}
			out := serve(s, request(s, "GET", "/api/captures/"+strings.Repeat("1", 32)+"/download/"+format, "", cookie, csrf))
			if out.Code != 502 && out.Code != 409 {
				t.Fatal("unsafe response", out.Code)
			}
			if out.Header().Get("Content-Disposition") != "" {
				t.Fatal("error marked as file")
			}
		})
	}
}
