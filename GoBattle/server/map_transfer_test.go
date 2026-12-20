// クライアントへのマップデータ転送を検証するテスト。

package server

import (
	"encoding/json"
	"os"
	"strings"
	"testing"

	"hkframework/battle/simulation"
)

// TestMapTransferImmutableAndBoundedはファイル再読込みなしの一致したソースだけを配信する。
func TestMapTransferImmutableAndBounded(t *testing.T) {
	data, err := os.ReadFile("testdata/Combat.hkmap")
	if err != nil {
		t.Fatal(err)
	}
	world, err := simulation.ParseMap(data)
	if err != nil {
		t.Fatal(err)
	}
	battle, err := New(world, simulation.DefaultBody(), 3, 0, DefaultSettings())
	if err != nil {
		t.Fatal(err)
	}
	if err = battle.SetMapSource(data, simulation.DefaultBody()); err != nil {
		t.Fatal(err)
	}
	original := string(data)
	data[0] = 'X'
	if battle.mapTransfer(adminCommand{operation: "map-manifest"}).code != 503 {
		t.Fatal("unassigned source served")
	}
	battle.managed = true
	battle.admission.active = true
	battle.admission.matchID = "match-1"
	manifest := battle.mapTransfer(adminCommand{operation: "map-manifest"}).transfer
	if manifest == nil || manifest.Manifest.Size != len(original) || len(manifest.Manifest.SHA256) != 64 {
		t.Fatal("manifest")
	}
	var received []byte
	for offset := 0; offset < len(original); {
		result := battle.mapTransfer(adminCommand{operation: "map-chunk", offset: offset})
		if result.code != 200 || len(result.transfer.Data) > 3072 {
			t.Fatal("chunk bound")
		}
		received = append(received, result.transfer.Data...)
		offset += len(result.transfer.Data)
	}
	if string(received) != original {
		t.Fatal("source mutated")
	}
	if battle.mapTransfer(adminCommand{operation: "map-chunk", offset: len(original)}).code != 400 {
		t.Fatal("offset accepted")
	}
	encoded, _ := json.Marshal(manifest)
	if strings.Contains(string(encoded), "testdata/") {
		t.Fatal("server path leaked")
	}
	if battle.SetMapSource([]byte(original), simulation.DefaultBody()) == nil {
		t.Fatal("source overwritten")
	}
}
