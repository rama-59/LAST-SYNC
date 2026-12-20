// 使用可能なマップの読込と選択を検証するテスト。

package server

import (
	"bytes"
	"encoding/json"
	"hkframework/battle/simulation"
	"os"
	"path/filepath"
	"testing"
)

func TestMapCatalogPrepareSwitch(t *testing.T) {
	dir := t.TempDir()
	source, _ := filepath.Abs("testdata/Combat.hkmap")
	other, _ := filepath.Abs("../../Data/Maps/CopperYard.hkmap")
	data, _ := json.Marshal([]map[string]string{{"id": "combat", "label": "fixture", "path": source}, {"id": "yard", "label": "Yard", "path": other}})
	path := filepath.Join(dir, "catalog.json")
	os.WriteFile(path, data, 0600)
	raw, err := os.ReadFile(source)
	if err != nil {
		t.Fatal(err)
	}
	world, err := simulation.ParseMap(raw)
	if err != nil {
		t.Fatal(err)
	}
	s, err := New(world, simulation.DefaultBody(), 20, 0, DefaultSettings())
	if err != nil {
		t.Fatal(err)
	}
	if err := s.LoadMapCatalog(path, simulation.DefaultBody()); err != nil {
		t.Fatal(err)
	}
	var output bytes.Buffer
	s.EnableLobby(nil, &output)
	original := s.fingerprint
	if s.handleControl("lobby-prepare a 1 2 60000 0 0 missing") || s.admission.active || s.fingerprint != original {
		t.Fatal("unknown partially applied")
	}
	if !s.handleControl("lobby-prepare a 1 2 60000 0 0 yard") {
		t.Fatal("select")
	}
	hash := s.mapManifest.SHA256
	if s.fingerprint != s.mapCatalog["yard"].fingerprint || hash == "" {
		t.Fatal("wrong map")
	}
	if s.handleControl("lobby-prepare b 1 2 60000 0 0 combat") || s.mapManifest.SHA256 != hash {
		t.Fatal("live switch")
	}
	s.handleControl("lobby-reset")
	if s.handleControl("lobby-prepare b 3 2 60000 0 0 combat") || s.mapManifest.SHA256 != hash {
		t.Fatal("invalid prepare changed map")
	}
	if !s.handleControl("lobby-prepare b 1 2 60000 0 0 combat") || s.mapManifest.SHA256 == hash {
		t.Fatal("switch after reset")
	}
	if s.LoadMapCatalog(path, simulation.DefaultBody()) == nil {
		t.Fatal("reload allowed")
	}
}
func TestMapCatalogRejectsMalformed(t *testing.T) {
	for _, data := range []string{`[]`, `[{"id":"../escape","label":"x","path":"no"}]`, `[{"id":"x","label":"x","path":"missing.hkmap"}]`, `[] {}`} {
		p := filepath.Join(t.TempDir(), "catalog.json")
		os.WriteFile(p, []byte(data), 0600)
		if combatWorld(t).LoadMapCatalog(p, simulation.DefaultBody()) == nil {
			t.Fatal(data)
		}
	}
}

// TestTeamMapScale は実ファイルで全候補の安全性と4人目の水増しがないことを検証する。
func TestTeamMapScale(t *testing.T) {
	world := simulation.MapData{Name: "initial", Objects: []simulation.MapObject{{Type: simulation.PlayerSpawnObject}}}
	server, err := New(world, simulation.DefaultBody(), 100, 0, DefaultSettings())
	if err != nil {
		t.Fatal(err)
	}
	if err := server.LoadMapCatalog("../../Data/Maps/server-catalog.json", simulation.DefaultBody()); err != nil {
		t.Fatal(err)
	}
	for id, candidate := range server.mapCatalog {
		for m := matchMode(1); m <= battleRoyale; m++ {
			want := m <= 3 || (m == 4 && (id == "ember-ravine" || id == "tidal-terrace"))
			if id == "copper-basin-100" || id == "shale-delta-100" {
				want = m == battleRoyale
			}
			if candidate.supportsMode(m) != want {
				t.Fatalf("mode %d / %s", m, id)
			}
		}
	}
	server.EnableLobby(nil, nil)
	if server.handleControl("lobby-prepare too-many 8 8 60000 0 0 copper-yard mode=4") || server.admission.active {
		t.Fatal("six-spawn map accepted 4v4")
	}
	if !server.handleControl("lobby-prepare full 8 8 60000 0 0 ember-ravine mode=4") || server.fingerprint != server.mapCatalog["ember-ravine"].fingerprint {
		t.Fatal("new 4v4 map")
	}
	if !server.handleControl("lobby-reset") || !server.handleControl("lobby-prepare small 2 2 60000 0 0 solstice-court mode=1") || server.fingerprint != server.mapCatalog["solstice-court"].fingerprint {
		t.Fatal("worker did not switch")
	}
	yard := server.mapCatalog["copper-yard"]
	yard.allowedModes[4] = true
	if yard.supportsMode(4) {
		t.Fatal("synthesized fourth spawn")
	}
	br := server.mapCatalog["copper-basin-100"]
	br.spawns[99].Position = br.spawns[0].Position
	if br.supportsMode(battleRoyale) {
		t.Fatal("overlapping BR spawns accepted")
	}
	for i := 1; i < len(yard.spawns); i++ {
		if (yard.spawns[i].Position[0] < 0) == (yard.spawns[0].Position[0] < 0) {
			yard.spawns[i].Position = yard.spawns[0].Position
			break
		}
	}
	if yard.supportsMode(2) {
		t.Fatal("overlapping spawns accepted")
	}
}
