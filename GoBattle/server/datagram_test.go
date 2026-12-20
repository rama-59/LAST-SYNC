// UDP データグラムの送信とバッチ処理を検証するテスト。

package server

import (
	"errors"
	"net"
	"testing"
	"time"

	"hkframework/battle/protocol"
)

func TestPartialBatchDoesNotDuplicateCompletedDatagrams(t *testing.T) {
	battle, _, _ := testServer(t)
	client, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer client.Close()
	peer := &session{id: 2, addresses: map[string]*net.UDPAddr{"test": client.LocalAddr().(*net.UDPAddr)}}
	// 先頭だけ実送信して部分失敗を再現し、残りの通常送信で先頭を重複させないことを確認する。
	battle.batchWriter = func(packets []outboundDatagram) (int, error) {
		if _, err := battle.connection.WriteToUDP(packets[0].data, packets[0].address); err != nil {
			return 0, err
		}
		return 1, errors.New("injected partial write")
	}
	battle.inDeliveryTick = true
	for index := 0; index < 3; index++ {
		if err = battle.send(peer, protocol.QuantizedSnapshot, []byte{byte(index)}); err != nil {
			t.Fatal(err)
		}
	}
	if len(battle.batchPending) != 3 {
		t.Fatal("not queued")
	}
	if err = battle.flushDatagrams(); err != nil {
		t.Fatal(err)
	}
	if len(battle.batchPending) != 0 {
		t.Fatal("payload references retained")
	}
	client.SetReadDeadline(time.Now().Add(time.Second))
	var buffer [1500]byte
	for index := 0; index < 3; index++ {
		size, _, err := client.ReadFromUDP(buffer[:])
		if err != nil {
			t.Fatal(err)
		}
		packet, err := protocol.DecodePacket(buffer[:size])
		if err != nil {
			t.Fatal(err)
		}
		if packet.Payload[0] != byte(index) {
			t.Fatal("completed prefix retransmitted")
		}
	}
	noCombatPacket(t, client)
	if battle.canBatch(protocol.DamageApplied) {
		t.Fatal("immediate damage queued")
	}
	if battle.canBatch(protocol.Reliable) {
		t.Fatal("reliable delivery changed")
	}
}
