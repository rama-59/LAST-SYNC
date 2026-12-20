// 通信形式の検証に使うフィクスチャを生成するファイル。

// protocolfixtures は実際のGoエンコーダーを使い、現行版の相互運用検証用パケットを生成する。
package main

import (
	"encoding/binary"
	"fmt"
	"hkframework/battle/protocol"
	"os"
	"path/filepath"
)

// must はエラーがあれば panic する（フィクスチャ生成ツール用の簡易エラー処理）。
func must(err error) {
	if err != nil {
		panic(err)
	}
}

// main は C++ 側との互換確認に使う通信データの見本ファイルを、引数のディレクトリへ書き出す。
func main() {
	if len(os.Args) != 2 {
		panic("usage: protocolfixtures DIRECTORY")
	}
	dir := os.Args[1]
	must(os.MkdirAll(dir, 0755))
	save := func(name string, data []byte, err error) {
		must(err)
		must(os.WriteFile(filepath.Join(dir, name), data, 0644))
	}
	definitions := []protocol.SlotDefinition{
		{Scoped: true, EffectiveTick: 90, Slot: 0, Generation: 1, Active: true, ClientID: 2, ObjectID: 101, Anchor: protocol.PublicState{Position: [3]int32{100, 200, 300}, Alive: true}},
		{Scoped: true, EffectiveTick: 90, Slot: 1, Generation: 3, Active: true, ClientID: 3, ObjectID: 102, Anchor: protocol.PublicState{Position: [3]int32{-400, 200, 300}, Alive: true}},
	}
	b, e := protocol.EncodeVisibilityDefinitions(definitions)
	save("definitions.bin", b, e)
	// 自分のページと他者の定義を別々に届け、通常レコードが届く前の表示を検証する。
	entry := definitions[1]
	entry.EffectiveTick = 100
	entry.Anchor.Position[0] = -425
	entry.Anchor.Yaw = 64
	b, e = protocol.EncodeCurrentVisibilityDefinitions([]protocol.SlotDefinition{entry})
	save("current-entry.bin", b, e)
	entry.EffectiveTick = 105
	entry.Anchor.Position[0] = 625
	b, e = protocol.EncodeCurrentVisibilityDefinitions([]protocol.SlotDefinition{entry})
	save("current-reentry.bin", b, e)
	identities := []protocol.PlayerIdentityRecord{{Slot: 0, Generation: 1, ClientID: 2, Name: "Player 日本語"}, {Slot: 1, Generation: 3, ClientID: 3, Name: "Other"}}
	b, e = protocol.EncodePlayerIdentities(0x0102030405060708, 100, identities)
	save("identities.bin", b, e)
	identities[1].Name = "Updated 日本語"
	b, e = protocol.EncodePlayerIdentities(0x0102030405060708, 104, identities[1:])
	save("identity-update.bin", b, e)
	metas := []protocol.PlayerMeta{{Slot: 0, Generation: 1, ClientID: 2, Kills: 4, Deaths: 2, Reloading: true, ReloadStartTick: 95}, {Slot: 1, Generation: 3, ClientID: 3, Kills: 1}, {Slot: 2, Generation: 1, ClientID: 4, Kills: 9, Winner: true}}
	b, e = protocol.EncodeIdentifiedMetadata(100, metas)
	save("metadata.bin", b, e)
	own := protocol.OwnState{Slot: 0, Generation: 1, Position: [3]int32{1001, 2002, 3003}, HP: 87, Ammo: 18, Vertical: 7313, Grounded: true, Sequence: 100}
	state := protocol.PublicState{Position: [3]int32{100, 200, 300}, Yaw: 64, Pitch: 64, Movement: protocol.Crouching, Alive: true, ADS: true, Reloading: true}
	other := protocol.PublicState{Position: [3]int32{-400, 200, 300}, Yaw: 128, Pitch: 70, Movement: protocol.Sprinting, Alive: true}
	r0, e := protocol.EncodeDeltaPublicRecord(0, 1, state, protocol.PublicState{}, 0, true, false)
	must(e)
	r1, e := protocol.EncodeDeltaPublicRecord(1, 3, other, protocol.PublicState{}, 0, true, false)
	must(e)
	b, _, e = protocol.EncodeDeltaSnapshot(100, 30000, 1, 7, 0x0102030405060708, 0, own, [][]byte{r0})
	save("page0.bin", b, e)
	b, _, e = protocol.EncodeDeltaSnapshot(100, 30000, 1, 7, 0x0102030405060708, 1, own, [][]byte{r1})
	save("page1.bin", b, e)
	other.Position[0] += 2
	r1, e = protocol.EncodeDeltaPublicRecord(1, 3, other, definitions[1].Anchor, 3, false, false)
	must(e)
	// 差分基準は定義時の初期姿勢ではなく、tick 100で送信した姿勢を使う。
	base := other
	base.Position[0] -= 2
	transition, err := protocol.QuantizePublic(protocol.PlayerState{CrouchStep: 6, Crouching: true})
	must(err)
	other.Movement = transition.Movement
	r1, e = protocol.EncodeDeltaPublicRecord(1, 3, other, base, 3, false, false)
	must(e)
	own.Sequence = 103
	b, _, e = protocol.EncodeDeltaSnapshot(103, 29950, 1, 7, 0x0102030405060708, 0, own, [][]byte{r1})
	save("delta.bin", b, e)
	trace, e := protocol.EncodeQuantizedTrace(protocol.Trace{ShotID: 17, ShooterID: 3, Tick: 103, Origin: [3]float32{-4, 2, 3}, Endpoint: [3]float32{8, 2, 3}, Kind: 2}, 1, 3)
	save("trace.bin", trace, e)
	events := []protocol.CombatEvent{{Type: protocol.QuantizedShotTrace, Payload: trace}}
	bundle, _, e := protocol.EncodeCombatEvents(103, events)
	save("events.bin", bundle, e)
	bundled, _, e := protocol.EncodeDeltaSnapshotEvents(b, 103, events)
	save("bundled.bin", bundled, e)
	definitions[1].Active = false
	definitions[1].EffectiveTick = 104
	b, e = protocol.EncodeVisibilityDefinitions(definitions[1:])
	save("leave.bin", b, e)
	definitions[1].Active = true
	definitions[1].EffectiveTick = 105
	b, e = protocol.EncodeVisibilityDefinitions(definitions[1:])
	save("reenter.bin", b, e)
	definitions[1].Active = false
	definitions[1].Generation++
	definitions[1].EffectiveTick = 106
	b, e = protocol.EncodeVisibilityDefinitions(definitions[1:])
	save("retire.bin", b, e)
	// uint32のTickとuint16の入力ACKが折り返すケースを、正確な差分基準で検証する。
	wrapDefinition := definitions[0]
	wrapDefinition.EffectiveTick = 0xfffffff0
	b, e = protocol.EncodeVisibilityDefinitions([]protocol.SlotDefinition{wrapDefinition})
	save("wrap-definitions.bin", b, e)
	ticks := []uint32{0xfffffff8, 0xfffffffb, 0xfffffffe, 1}
	sequences := []uint16{32760, 65520, 65534, 1}
	for i, tick := range ticks {
		own.Sequence = sequences[i]
		record, err := protocol.EncodeDeltaPublicRecord(0, 1, state, state, 3, i == 0, false)
		must(err)
		b, _, e = protocol.EncodeDeltaSnapshot(tick, 30000, 1, 7, 0x0102030405060708, 0, own, [][]byte{record})
		save(fmt.Sprintf("wrap-%d.bin", i), b, e)
	}
	b, _, e = protocol.EncodeDeltaSnapshot(4, 30000, 1, 8, 0x0102030405060708, 0, own, [][]byte{r0})
	save("wrap-epoch.bin", b, e)
	ackBase := binary.BigEndian.AppendUint32(nil, 2)
	ackBase = binary.BigEndian.AppendUint32(ackBase, 100)
	ackBase = append(ackBase, 1, 'A')
	ackBase = binary.BigEndian.AppendUint64(ackBase, 77)
	b, e = protocol.AppendDeltaJoinAck(ackBase, 0x0102030405060708)
	save("join.bin", b, e)
	if bytes, err := os.ReadFile(filepath.Join(dir, "cpp-command.bin")); err == nil {
		commands, ack, err := protocol.DecodeDeltaCommands(bytes, 2)
		must(err)
		if len(commands) != 1 || commands[0].Buttons != protocol.ButtonCrouch|protocol.ButtonSprint || ack.StreamID != 0x0102030405060708 || len(ack.Receipts) == 0 {
			panic("C++ ACK mismatch")
		}
		fmt.Println("PASS Go decoded C++ command and selective ACK")
	}
	fmt.Printf("PASS v%d golden fixtures\n", protocol.ProtocolVersion)
}
