package webcontrol

import (
	"encoding/json"
	"io"
	"mime"
	"net/http"
	"strconv"
	"strings"
)

const captureDownloadLimit = 128 * 1024

func validatedCapture(w http.ResponseWriter, r *http.Request, path string) ([]byte, bool) {
	if path == "/v1/captures/stop" {
		var req struct {
			ID string `json:"capture_id"`
		}
		if !decodeBody(w, r, &req) {
			return nil, false
		}
		if !hexID(req.ID, 32) {
			fail(w, 400, "invalid capture ID")
			return nil, false
		}
		body, _ := json.Marshal(req)
		return body, true
	}
	var req struct {
		ID       string `json:"capture_id"`
		VM       string `json:"vm_id"`
		Match    string `json:"match_id"`
		Duration int    `json:"duration_seconds"`
		Events   int    `json:"max_events"`
	}
	if !decodeBody(w, r, &req) {
		return nil, false
	}
	if !hexID(req.ID, 32) || !identifier(req.VM) || !identifier(req.Match) || req.Duration < 1 || req.Duration > 300 || req.Events < 1 || req.Events > 512 {
		fail(w, 400, "invalid capture target or limits")
		return nil, false
	}
	body, _ := json.Marshal(req)
	return body, true
}

// Fixed IDs and formats only. This is a separate, small download path rather
// than an unbounded file proxy. Authentication/Origin/roles run in ServeHTTP.
func (s *Server) downloadCapture(w http.ResponseWriter, r *http.Request) {
	parts := strings.Split(strings.TrimPrefix(r.URL.Path, "/api/captures/"), "/")
	if len(parts) != 3 || !hexID(parts[0], 32) || parts[1] != "download" || parts[2] != "json" && parts[2] != "csv" {
		fail(w, 404, "capture download not allowed")
		return
	}
	request, err := http.NewRequestWithContext(r.Context(), "GET", "http://"+s.cfg.Upstream+"/v1/captures/"+parts[0]+"/download/"+parts[2], nil)
	if err != nil {
		fail(w, 502, "capture download unavailable")
		return
	}
	request.Host = s.cfg.UpstreamHost
	request.Header.Set("Authorization", "Bearer "+s.cfg.AdminToken)
	response, err := s.client.Do(request)
	if err != nil {
		fail(w, 504, "capture download unavailable")
		return
	}
	defer response.Body.Close()
	data, err := io.ReadAll(io.LimitReader(response.Body, captureDownloadLimit+1))
	if err != nil || len(data) > captureDownloadLimit {
		fail(w, 502, "capture download exceeds limit")
		return
	}
	if response.StatusCode != 200 {
		code := response.StatusCode
		if code < 400 || code > 599 {
			code = 502
		}
		fail(w, code, "capture not available for download; stop and confirm the saved state")
		return
	}
	kind := "application/json"
	if parts[2] == "csv" {
		kind = "text/csv"
	} else if !json.Valid(data) {
		fail(w, 502, "invalid capture JSON")
		return
	}
	mediaType, _, mediaErr := mime.ParseMediaType(response.Header.Get("Content-Type"))
	if mediaErr != nil || mediaType != kind {
		fail(w, 502, "invalid capture format")
		return
	}
	w.Header().Set("Content-Type", kind+"; charset=utf-8")
	w.Header().Set("Content-Disposition", `attachment; filename="traffic-`+parts[0]+`.`+parts[2]+`"`)
	w.Header().Set("Content-Length", strconv.Itoa(len(data)))
	_, _ = w.Write(data)
}
