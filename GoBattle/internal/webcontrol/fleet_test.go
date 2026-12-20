package webcontrol

import (
	"net/http/httptest"
	"strings"
	"testing"
)

func TestFleetProxyMethodsAndMutation(t *testing.T) {
	if _, ok := route("/api/fleet", "GET"); !ok {
		t.Fatal("missing monitor")
	}
	if _, ok := route("/api/fleet/limit", "GET"); ok {
		t.Fatal("limit GET accepted")
	}
	if _, ok := route("/api/fleet", "POST"); ok {
		t.Fatal("monitor POST accepted")
	}
	for _, tc := range []struct {
		body string
		ok   bool
	}{
		{`{"vm":"tdm","expected_limit":2,"limit":0}`, true},
		{`{"vm":"tdm","expected_limit":2,"limit":0,"limit":1}`, false},
		{`{"vm":"tdm","limit":1}`, false},
		{`{"vm":"../a","limit":1,"expected_limit":2}`, false},
	} {
		r := httptest.NewRequest("POST", "/api/fleet/limit", strings.NewReader(tc.body))
		r.Header.Set("Content-Type", "application/json")
		_, ok := validatedMutation(httptest.NewRecorder(), r, "/v1/fleet/limit")
		if ok != tc.ok {
			t.Error(tc.body, ok)
		}
	}
}
