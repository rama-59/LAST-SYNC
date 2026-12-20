// 通信や入力に対する保護処理の回帰確認を検証するテスト。

package server

import (
	"os"
	"testing"
	"time"

	"hkframework/battle/protocol"
)

// 1 秒に 3 件までしか通さず、窓が空けば再び通すことを確認する。
func TestChatRateLimit(t *testing.T) {
	peer := &session{id: 2}
	now := time.Now()

	for count := 0; count < chatLimitPerWindow; count++ {
		if !peer.allowChat(now) {
			t.Fatal("chat within the limit was rejected")
		}
	}
	if peer.allowChat(now) {
		t.Fatal("chat over the limit was accepted")
	}

	// 窓の長さだけ経てば数え直される
	if !peer.allowChat(now.Add(chatWindow)) {
		t.Fatal("chat after the window was rejected")
	}
}

// 連投しても他の参加者の再送キューが増え続けないことを確認する。
func TestChatFloodDoesNotFillOtherBacklog(t *testing.T) {
	battle := combatWorld(t)
	sender := battle.sessions[2]
	receiver := battle.sessions[3]
	now := time.Now()

	// 本文 1 byte のチャット。先頭 4 byte の送信者 ID は受信側で上書きされる。
	chat := []byte{0, 0, 0, 0, 0, 1, 'a'}
	for count := 0; count < 200; count++ {
		battle.message(sender, nil, protocol.Chat, chat, now)
	}

	if receiver.deliveryFailed {
		t.Fatal("chat flood disconnected another player")
	}
	if receiver.reliable.PendingCount() > chatLimitPerWindow {
		t.Fatal("chat flood filled the other player's backlog")
	}
}

// 再送が破綻した接続からの Handshake で、試合全体が止まらないことを確認する。
func TestHandshakeFromFailedPeerDoesNotStopServer(t *testing.T) {
	battle, _, address := testServer(t)
	join, err := os.ReadFile("../protocol/testdata/join.bin")
	if err != nil {
		t.Fatal(err)
	}
	now := time.Now()
	if err = battle.handshake(address, join, now); err != nil {
		t.Fatal(err)
	}
	peer := battle.sessions[2]

	// 未確認の通知を積み続けて再送キューを破綻させる
	for count := 0; count <= protocol.MaxReliableBacklog+1; count++ {
		peer.reliable.Queue(protocol.Chat, []byte{0})
	}
	peer.deliveryFailed = true

	if err = battle.handshake(address, join, now); err != nil {
		t.Fatal("handshake from a failed peer returned an error:", err)
	}

	packet := protocol.Packet{Type: protocol.ReliableAck}
	if err = battle.receive(address, packet, now); err != nil {
		t.Fatal("packet from a failed peer returned an error:", err)
	}
}

// 古すぎる発射 Tick が、巻き戻しの上限より前に引き戻されることを確認する。
func TestOldestShotTick(t *testing.T) {
	battle := combatWorld(t)

	// 試合開始直後は 0 が下限
	battle.tick = 5
	if battle.oldestShotTick() != 0 {
		t.Fatal("early tick must clamp to zero")
	}

	// 既定は巻き戻し 250ms (15 Tick) + 許容 100ms (6 Tick) = 21 Tick
	battle.tick = 1000
	if battle.oldestShotTick() != 979 {
		t.Fatal("oldest shot tick", battle.oldestShotTick())
	}
}
