package server

import (
	"encoding/binary"
	"hkframework/battle/protocol"
	"testing"
	"time"
)

// 表示名は可視定義より先に配信され、得点変更では再送せず名前変更時だけ更新する。
func TestPlayerNamesReliableAndOnlyOnIdentityChanges(t *testing.T) {
	battle := quantizedWorld(t)
	peer := battle.sessions[2]
	battle.players[2].name = "Local Player"
	battle.players[3].name = "日本語 Other"
	now := time.Now()
	if err := battle.ensureDeltaPeer(peer); err != nil {
		t.Fatal(err)
	}
	request := binary.BigEndian.AppendUint64([]byte{1}, peer.quantized.delta.StreamID)
	if err := battle.message(peer, nil, protocol.PlayerIdentity, request, now); err != nil {
		t.Fatal(err)
	}
	if err := battle.queueDefinitions(peer, now); err != nil {
		t.Fatal(err)
	}
	payload, err := peer.reliable.Bundle()
	if err != nil {
		t.Fatal(err)
	}
	entries, err := protocol.DecodeReliable(payload)
	if err != nil {
		t.Fatal(err)
	}
	if len(entries) == 0 || entries[0].Type != protocol.PlayerIdentity {
		t.Fatal("names must precede definitions")
	}
	stream, _, identities, err := protocol.DecodePlayerIdentities(entries[0].Payload)
	if err != nil || stream != peer.quantized.delta.StreamID || len(identities) != 2 {
		t.Fatal("invalid identities", identities, err)
	}
	found := false
	for _, identity := range identities {
		if identity.ClientID == 3 && identity.Name == "日本語 Other" {
			found = true
		}
	}
	if !found {
		t.Fatal("assigned name not delivered")
	}
	peer.reliable.OnAck(entries[len(entries)-1].Sequence)
	battle.players[3].state.Kills++
	if err := battle.queueDefinitions(peer, now.Add(time.Second)); err != nil {
		t.Fatal(err)
	}
	payload, err = peer.reliable.Bundle()
	if err != nil {
		t.Fatal(err)
	}
	entries, err = protocol.DecodeReliable(payload)
	if err != nil {
		t.Fatal(err)
	}
	for _, entry := range entries {
		if entry.Type == protocol.PlayerIdentity {
			t.Fatal("score change resent names")
		}
	}
	peer.reliable.OnAck(entries[len(entries)-1].Sequence)
	battle.players[3].name = "New Name"
	if err := battle.queueDefinitions(peer, now.Add(2*time.Second)); err != nil {
		t.Fatal(err)
	}
	payload, err = peer.reliable.Bundle()
	if err != nil {
		t.Fatal(err)
	}
	entries, err = protocol.DecodeReliable(payload)
	if err != nil {
		t.Fatal(err)
	}
	if len(entries) != 1 || entries[0].Type != protocol.PlayerIdentity {
		t.Fatal("name change not sent alone", entries)
	}
	_, _, identities, err = protocol.DecodePlayerIdentities(entries[0].Payload)
	if err != nil || len(identities) != 1 || identities[0].Name != "New Name" {
		t.Fatal("new name missing", identities, err)
	}
}

// 旧v30クライアントには新種別を送らず、別接続の要求で名前配信を有効化しません。
func TestPlayerNamesRequireMatchingOptIn(t *testing.T) {
	battle := quantizedWorld(t)
	peer := battle.sessions[2]
	now := time.Now()
	if err := battle.queueDefinitions(peer, now); err != nil {
		t.Fatal(err)
	}
	bundle, err := peer.reliable.Bundle()
	if err != nil {
		t.Fatal(err)
	}
	entries, err := protocol.DecodeReliable(bundle)
	if err != nil {
		t.Fatal(err)
	}
	for _, entry := range entries {
		if entry.Type == protocol.PlayerIdentity {
			t.Fatal("old client received an unknown reliable type")
		}
	}
	stream := peer.quantized.delta.StreamID
	for _, request := range [][]byte{nil, {1}, binary.BigEndian.AppendUint64([]byte{1}, stream^1),
		binary.BigEndian.AppendUint64([]byte{2}, stream)} {
		if err := battle.message(peer, nil, protocol.PlayerIdentity, request, now); err != nil {
			t.Fatal(err)
		}
		if peer.quantized.identitiesEnabled {
			t.Fatal("invalid request enabled names")
		}
	}
	request := binary.BigEndian.AppendUint64([]byte{1}, stream)
	if err := battle.message(peer, nil, protocol.PlayerIdentity, request, now); err != nil {
		t.Fatal(err)
	}
	if !peer.quantized.identitiesEnabled {
		t.Fatal("matching request did not enable names")
	}
}
