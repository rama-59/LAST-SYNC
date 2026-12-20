// 管理サイトからロビーの予約時に渡す AOI 文書と、worker 再利用時の採用範囲を検証する。
package server

import (
	"bytes"
	"encoding/base64"
	"encoding/json"
	"strings"
	"testing"
)

// TestReservedInterestDocument は不完全な値や未知の項目が既定値に化けないことを確認する。
func TestReservedInterestDocument(t *testing.T) {
	opts := DefaultInterestOptions()
	b, err := json.Marshal(opts)
	if err != nil {
		t.Fatal(err)
	}
	valid := string(b)
	if got, err := DecodeInterestOptions(b); err != nil || got != opts {
		t.Fatal(got, err)
	}
	for _, doc := range []string{"null", "{}", valid + "{}", strings.Replace(valid, `"maxOthers":32`, `"maxOthers":33`, 1),
		strings.Replace(valid, `"nearEnter":60,`, "", 1), strings.Replace(valid, `"nearEnter":60`, `"nearEnter":null`, 1),
		strings.Replace(valid, `"maxOthers":32`, `"maxOthers":32,"maxOthers":32`, 1), valid[:len(valid)-1] + `,"unknown":false}`} {
		if _, err := DecodeInterestOptions([]byte(doc)); err == nil {
			t.Errorf("accepted %s", doc)
		}
	}
}

// TestReservedInterestOnWorkerReuse は拒否された予約、稼働中の再設定、旧ロビー形式への再利用を確認する。
func TestReservedInterestOnWorkerReuse(t *testing.T) {
	battle, _, _ := testServer(t)
	var replies bytes.Buffer
	battle.EnableLobby(nil, &replies)
	battle.admin = &AdminEndpoint{instance: "test", revision: 1}
	first := DefaultInterestOptions()
	first.NearEnter, first.NearExit, first.FarEnter, first.FarExit = 50, 80, 110, 160
	first.ConeEnterDegrees, first.ConeExitDegrees, first.MaxOthers = 100, 120, 18
	data, err := json.Marshal(first)
	if err != nil {
		t.Fatal(err)
	}
	suffix := " aoi=" + base64.RawURLEncoding.EncodeToString(data)
	cmd := "lobby-prepare match-1 1 2 1000 100 100"
	for _, bad := range []string{" aoi=!", " aoi=e30", " unknown-map" + suffix, suffix + suffix} {
		if battle.handleControl(cmd+bad) || replies.Len() != 0 || battle.activeInterest != DefaultInterestOptions() {
			t.Fatal("invalid prepare changed state", bad)
		}
	}
	if !battle.handleControl(cmd+suffix) || battle.adminState().AOI != first || battle.interest != first.limits() || !strings.Contains(replies.String(), "HKLOBBY READY match-1") {
		t.Fatal("reservation not reflected in worker", replies.String())
	}
	if battle.handleControl("lobby-prepare match-2 1 2 1000 100 100") || battle.adminState().AOI != first {
		t.Fatal("active match changed")
	}
	if !battle.handleControl("lobby-reset") || !battle.handleControl("lobby-prepare match-2 1 2 1000 100 100") || battle.adminState().AOI != battle.startupInterest || battle.interest != battle.startupInterest.limits() {
		t.Fatal("previous match settings leaked")
	}
}
