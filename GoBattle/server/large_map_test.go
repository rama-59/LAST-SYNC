package server

import (
	"hkframework/battle/simulation"
	"os"
	"testing"
)

func TestCopperBasin100DistributionAndCatalog(t *testing.T) {
	raw, err := os.ReadFile("../../Data/Maps/CopperBasin100.hkmap")
	if err != nil {
		t.Fatal(err)
	}
	world, err := simulation.ParseMap(raw)
	if err != nil {
		t.Fatal(err)
	}
	body := simulation.DefaultBody()
	s, err := New(world, body, 20, 0, DefaultSettings())
	if err != nil {
		t.Fatal(err)
	}
	if err = s.SetMapSource(raw, body); err != nil {
		t.Fatal(err)
	}
	if len(s.mapManifest.Models) != 0 {
		t.Fatal("download would require missing assets")
	}
	if err = s.LoadMapCatalog("../../Data/Maps/server-catalog.json", body); err != nil {
		t.Fatal(err)
	}
	candidate := s.mapCatalog["copper-basin-100"]
	if candidate == nil || candidate.fingerprint != s.fingerprint {
		t.Fatal("catalog identity mismatch")
	}
}
