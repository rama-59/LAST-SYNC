// サーバー設定の既定値、読込と検証を検証するテスト。

package server

import (
	"bytes"
	"encoding/hex"
	"log"
	"math"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
)

func TestSettingsFileDefaultsPartialAndInvalid(t *testing.T) {
	defaults, err := LoadSettings("")
	if err != nil {
		t.Fatal(err)
	}
	if defaults != (Settings{3, 100, 2.5, 250, 100}) {
		t.Fatal(defaults)
	}
	path := filepath.Join(t.TempDir(), "battle.json")
	if _, err := LoadSettings(path); err == nil {
		t.Fatal("missing file accepted")
	}
	if err := os.WriteFile(path, []byte(`{"snapshot_interval_ticks":6,"max_rewind_ms":125}`), 0600); err != nil {
		t.Fatal(err)
	}
	settings, err := LoadSettings(path)
	if err != nil {
		t.Fatal(err)
	}
	if settings != (Settings{6, 100, 2.5, 125, 100}) {
		t.Fatal(settings)
	}
	// ファイルを書き換えても既に作った設定は変わらず、再読込みで初めて変わる。
	if err := os.WriteFile(path, []byte(`{"remote_correction_speed":0}`), 0600); err != nil {
		t.Fatal(err)
	}
	if settings.RemoteCorrectionSpeed != 2.5 {
		t.Fatal("live setting changed")
	}
	reloaded, err := LoadSettings(path)
	if err != nil {
		t.Fatal(err)
	}
	if reloaded.RemoteCorrectionSpeed != 0 {
		t.Fatal(reloaded)
	}
	for _, data := range []string{
		``, `null`, `[]`, `{`, `{}`, `{"snapshot_interval_ticks":0}`, `{"snapshot_interval_ticks":61}`,
		`{"snapshot_interval_ticks":-1}`, `{"snapshot_interval_ticks":1.5}`, `{"snapshot_interval_ticks":4294967296}`,
		`{"remote_interpolation_delay_ms":1001}`, `{"remote_interpolation_delay_ms":-1}`,
		`{"remote_correction_speed":-0.1}`, `{"remote_correction_speed":10.1}`, `{"remote_correction_speed":1e100}`,
		`{"max_rewind_ms":501}`, `{"max_rewind_ms":-1}`, `{"rewind_warning_tolerance_ms":1001}`,
		`{"snapshot_interval_tick":3}`, `{"max_rewind_ms":null}`, `{"max_rewind_ms":"250"}`,
		`{"max_rewind_ms":1,"max_rewind_ms":2}`, `{} {}`, `{} trailing`,
	} {
		t.Run(data, func(t *testing.T) {
			if err := os.WriteFile(path, []byte(data), 0600); err != nil {
				t.Fatal(err)
			}
			got, err := LoadSettings(path)
			if data == `{}` {
				if err != nil {
					t.Fatal(err)
				}
				if got != defaults {
					t.Fatal(got)
				}
				return
			}
			if err == nil {
				t.Fatalf("accepted %q: %+v", data, got)
			}
		})
	}
	for _, speed := range []float32{float32(math.NaN()), float32(math.Inf(1)), float32(math.Inf(-1))} {
		settings := defaults
		settings.RemoteCorrectionSpeed = speed
		if settings.Validate() == nil {
			t.Fatal("nonfinite speed")
		}
	}
	for _, settings := range []Settings{{1, 0, 0, 0, 0}, {60, 1000, 10, 500, 1000}} {
		if err := settings.Validate(); err != nil {
			t.Fatal(err)
		}
	}
}

func TestSettingsNotificationAndCadenceInBothModes(t *testing.T) {
	for _, managed := range []bool{false, true} {
		t.Run(map[bool]string{false: "standalone", true: "managed"}[managed], func(t *testing.T) {
			battle, client, address := testServer(t)
			battle.settings = Settings{6, 49, 1.25, 125, 80}
			join, err := os.ReadFile("../protocol/testdata/join.bin")
			if err != nil {
				t.Fatal(err)
			}
			if managed {
				var output bytes.Buffer
				battle.EnableLobby(nil, &output)
				decoded, err := protocol.DecodeJoin(join)
				if err != nil {
					t.Fatal(err)
				}
				if !battle.handleControl("lobby-prepare settings-test 1 2 60000 30000 15000") {
					t.Fatal("prepare")
				}
				if !battle.handleControl("lobby-admit person " + hex.EncodeToString(decoded.UserID[:]) + " 1") {
					t.Fatal("admit")
				}
			}
			now := time.Now()
			if err := battle.handshake(address, join, now); err != nil {
				t.Fatal(err)
			}
			if managed {
				answerAdmissionProbes(t, battle, client, address, now, [3]time.Duration{})
			}
			readPacket(t, client)
			packet := readPacket(t, client)
			entries, err := protocol.DecodeReliable(packet.Payload)
			if err != nil {
				t.Fatal(err)
			}
			if len(entries) != 1 {
				t.Fatal(entries)
			}
			if entries[0].Type != protocol.RuntimeSettings {
				t.Fatal(entries)
			}
			expected, err := protocol.EncodeSettings(battle.settings.networkSettings())
			if err != nil {
				t.Fatal(err)
			}
			if !bytes.Equal(entries[0].Payload, expected) {
				t.Fatal("runtime values not sent")
			}
			battle.sessions[2].reliable.OnAck(1)
			for tick := uint32(0); tick < 30; tick++ {
				if err := battle.fixedUpdate(now); err != nil {
					t.Fatal(err)
				}
				if (tick+1)%6 == 0 {
					snapshot := readDeltaPacket(t, client, battle.sessions[2])
					if snapshot.Tick != tick {
						t.Fatal("wrong cadence")
					}
				}
			}
			client.SetReadDeadline(time.Now().Add(10 * time.Millisecond))
			if _, _, err := client.ReadFromUDP(make([]byte, 1500)); err == nil {
				t.Fatal("extra snapshot")
			}
			if managed {
				if !battle.handleControl("lobby-reset") {
					t.Fatal("reset")
				}
				if battle.settings.SnapshotIntervalTicks != 6 {
					t.Fatal("reset lost startup settings")
				}
			}
		})
	}
}

func TestConfiguredRewindAndWarningDoesNotChangeHit(t *testing.T) {
	for _, maximum := range []uint32{0, 125, 250, 500} {
		for _, tolerance := range []uint32{0, 1000} {
			battle := combatWorld(t)
			battle.settings.MaxRewindMS = maximum
			battle.settings.RewindWarningToleranceMS = tolerance
			battle.tick = 100
			battle.history.Clear()
			for tick := uint32(37); tick <= 100; tick++ {
				battle.history.Record(2, simulation.Sample{Tick: tick, Alive: true, SpawnEpoch: 1})
				position := simulation.Vec3{0, 0, 100}
				if tick > 70 {
					position[0] = 50
				}
				battle.history.Record(3, simulation.Sample{Tick: tick, Position: position, Alive: true, SpawnEpoch: 1})
			}
			var output bytes.Buffer
			battle.diagnostics = log.New(&output, "", 0)
			shot := protocol.Command{ClientID: 2, Tick: 100, Sequence: 1, Buttons: 2, ViewDelayTicks: 100}
			battle.validateViewDelay(battle.players[2], shot)
			if err := battle.fire(battle.players[2], shot); err != nil {
				t.Fatal(err)
			}
			want := uint16(100)
			if maximum == 500 {
				want = 90
			}
			if battle.players[3].state.HP != want {
				t.Fatalf("rewind=%d tolerance=%d HP=%d", maximum, tolerance, battle.players[3].state.HP)
			}
			if battle.history.Count(3) != simulation.HistoryCapacity {
				t.Fatal("history capacity")
			}
		}
	}
	settings := DefaultSettings()
	settings.MaxRewindMS = 125
	if settings.maximumRewindTicks() != 7.5 {
		t.Fatal("fractional rewind rounded")
	}
	battle := combatWorld(t)
	var output bytes.Buffer
	battle.diagnostics = log.New(&output, "", 0)
	battle.tick = 100
	// 100 ms の許容差と等しい差は警告しない（推定 7.5、申告 1.5 Tick）。
	shot := protocol.Command{ClientID: 2, Tick: 100, ViewDelayTicks: 1.5}
	battle.validateViewDelay(battle.players[2], shot)
	if battle.players[2].rewindWarnings != 0 {
		t.Fatal("equal boundary warned")
	}
	shot.ViewDelayTicks = 1.49
	for index := 0; index < 61; index++ {
		battle.validateViewDelay(battle.players[2], shot)
	}
	if battle.players[2].rewindWarnings != 61 {
		t.Fatal("warning count")
	}
	if strings.Count(output.String(), "rewind warning") != 2 {
		t.Fatal("log rate", output.String())
	}
}

func TestFractionalRewindAndOldCommandHistoryEdge(t *testing.T) {
	for _, maximum := range []uint32{0, 125} {
		battle := combatWorld(t)
		battle.settings.MaxRewindMS = maximum
		battle.tick = 100
		battle.history.Clear()
		for tick := uint32(37); tick <= 100; tick++ {
			battle.history.Record(2, simulation.Sample{Tick: tick, Alive: true, SpawnEpoch: 1})
			// 92.5 Tick でだけ射線を横切る。整数丸めでは当たらない配置。
			position := simulation.Vec3{(float32(tick) - 92.5) * 4, 0, 100}
			battle.history.Record(3, simulation.Sample{Tick: tick, Position: position, Alive: true, SpawnEpoch: 1})
		}
		if err := battle.fire(battle.players[2], protocol.Command{Tick: 100, ViewDelayTicks: 100}); err != nil {
			t.Fatal(err)
		}
		want := uint16(100)
		if maximum == 125 {
			want = 90
		}
		if battle.players[3].state.HP != want {
			t.Fatal("fractional rewind", maximum, battle.players[3].state.HP)
		}
	}
	battle := combatWorld(t)
	battle.settings.MaxRewindMS = 0
	battle.tick = 100
	battle.history.Clear()
	for tick := uint32(37); tick <= 100; tick++ {
		position := simulation.Vec3{50, 0, 100}
		if tick == 37 {
			position[0] = 0
		}
		battle.history.Record(3, simulation.Sample{Tick: tick, Position: position, Alive: true, SpawnEpoch: 1})
	}
	// 上限 0 では、古い入力でも現在の相手位置を参照する。
	if err := battle.fire(battle.players[2], protocol.Command{Tick: 1, ViewDelayTicks: 100}); err != nil {
		t.Fatal(err)
	}
	if battle.players[3].state.HP != 100 {
		t.Fatal("old input bypassed the disabled rewind")
	}
}
