package webcontrol

import (
	"crypto/rand"
	"crypto/subtle"
	"encoding/hex"
	"net/http"
	"strings"
	"time"
)

const cookieName = "hk_web_session"

type session struct {
	csrf, role string
	expires    time.Time
}

func randomID(bytes int) string {
	b := make([]byte, bytes)
	if _, err := rand.Read(b); err != nil {
		panic("secure randomness unavailable")
	}
	return hex.EncodeToString(b)
}

func (s *Server) login(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	now := time.Now()
	if now.Sub(s.loginWindow) >= time.Minute {
		s.loginWindow, s.loginCount = now, 0
	}
	s.loginCount++
	limited := s.loginCount > 20
	s.mu.Unlock()
	if limited {
		fail(w, 429, "login rate exceeded; wait a minute")
		return
	}
	var body struct {
		Token string `json:"token"`
	}
	if !decodeBody(w, r, &body) {
		return
	}
	role := ""
	if subtle.ConstantTimeCompare([]byte(body.Token), []byte(s.cfg.OperatorToken)) == 1 {
		role = "operator"
	}
	if s.cfg.ViewerToken != "" && subtle.ConstantTimeCompare([]byte(body.Token), []byte(s.cfg.ViewerToken)) == 1 {
		role = "viewer"
	}
	if s.cfg.EnableTerminal && subtle.ConstantTimeCompare([]byte(body.Token), []byte(s.cfg.TerminalToken)) == 1 {
		role = "terminal"
	}
	if role == "" {
		fail(w, 401, "authentication failed")
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	for id, sess := range s.sessions {
		if !now.Before(sess.expires) {
			delete(s.sessions, id)
		}
	}
	if old, err := r.Cookie(cookieName); err == nil {
		delete(s.sessions, old.Value)
		s.terminal.stopOwner(old.Value)
	}
	if len(s.sessions) >= 32 {
		fail(w, 503, "session limit reached")
		return
	}
	id := randomID(32)
	sess := session{randomID(32), role, now.Add(time.Hour)}
	s.sessions[id] = sess
	s.setCookie(w, id, 3600)
	writeJSON(w, 200, map[string]string{"role": role, "csrf": sess.csrf})
}
func (s *Server) setCookie(w http.ResponseWriter, value string, age int) {
	http.SetCookie(w, &http.Cookie{Name: cookieName, Value: value, Path: "/", HttpOnly: true, Secure: strings.HasPrefix(s.cfg.Origin, "https://"), SameSite: http.SameSiteStrictMode, MaxAge: age})
}
func (s *Server) authenticate(r *http.Request) (session, bool) {
	c, err := r.Cookie(cookieName)
	if err != nil || !hexID(c.Value, 64) {
		return session{}, false
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	sess, ok := s.sessions[c.Value]
	if !ok || !time.Now().Before(sess.expires) {
		delete(s.sessions, c.Value)
		return session{}, false
	}
	return sess, true
}
