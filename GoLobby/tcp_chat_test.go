// TCP チャットの送信制限、保存と配信を検証するテスト。

// TCP経由の投稿について、保存前の配信禁止と再送・再接続・保存先再オープン時の二重配信防止を検証する。
package lobby

import (
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// ReadUntilWithoutChatは指定応答までにチャット配信がないことを確認する。
// 同じ接続の要求に対する応答を境界にして、それ以前の処理でキューに入った通知を検査する。
func ReadUntilWithoutChat(_t *testing.T, _client *tcpTestClient, _opcode byte, _requestID uint32) tcpTestFrame {
	_t.Helper()
	for index := 0; index < 200; index++ {
		frame := _client.Read(_t)
		if frame.opcode == TCP_CHAT_MESSAGE {
			_t.Fatal("duplicate or historical chat was broadcast")
		}
		if frame.opcode != _opcode {
			// Unsolicited snapshots can precede the response marker.
			continue
		}
		if frame.request == _requestID {
			return frame
		}
	}
	_t.Fatal("response marker missing")
	return tcpTestFrame{}
}

// TestTCPChatDurableDedupAndNoHistoryは再送・再接続・保存先の再オープン後も投稿を1行だけ保存し、履歴や重複投稿を配信しないことを確認する。
func TestTCPChatDurableDedupAndNoHistory(_t *testing.T) {
	path := filepath.Join(_t.TempDir(), "chat.jsonl")
	messageID := strings.Repeat("a", 32)

	for _, phase := range []string{"first-process", "restarted-process"} {
		_t.Run(phase, func(_t *testing.T) {
			store, err := OpenTCPChatStore(path)
			if err != nil {
				_t.Fatal(err)
			}
			_t.Cleanup(func() { store.Close() })
			config := DefaultTCPConfig()
			config.ChatStore = store
			lobby, _ := setup(_t, 2)
			address := StartTCPTest(_t, lobby, config)
			client := DialTCPTest(_t, address)
			client.Join(_t, lobby, "保存テスト")

			marker := client.Send(_t, TCP_SET_READY, []byte{0})
			ReadUntilWithoutChat(_t, client, TCP_READY_RESULT, marker)
			request := client.Send(_t, TCP_CHAT_SEND, TCPString(messageID), TCPString("保存する本文"))
			if phase == "first-process" {
				client.Until(_t, TCP_CHAT_MESSAGE, 0)
				// The record must exist before publication, not only after the ACK.
				data, readError := os.ReadFile(path)
				if readError != nil {
					_t.Fatal(readError)
				}
				var record TCPChatRecord
				if err := json.Unmarshal(data, &record); err != nil {
					_t.Fatal(err)
				}
				if record.PlayerID != client.id {
					_t.Fatal("server player identity was not persisted")
				}
				if record.Name != "保存テスト" {
					_t.Fatal("registered name missing")
				}
				if record.UnixSeconds <= 0 {
					_t.Fatal("server timestamp missing")
				}
			}
			ReadUntilWithoutChat(_t, client, TCP_CHAT_ACK, request)

			// A lost ACK can make a caller resubmit even though its first append committed.
			request = client.Send(_t, TCP_CHAT_SEND, TCPString(messageID), TCPString("保存する本文"))
			ReadUntilWithoutChat(_t, client, TCP_CHAT_ACK, request)
			client.conn.Close()

			reconnected := DialTCPTest(_t, address)
			reconnected.Join(_t, lobby, "保存テスト")
			request = reconnected.Send(_t, TCP_CHAT_SEND, TCPString(messageID), TCPString("保存する本文"))
			ReadUntilWithoutChat(_t, reconnected, TCP_CHAT_ACK, request)
			request = reconnected.Send(_t, TCP_CHAT_SEND, TCPString(messageID), TCPString("different body"))
			ReadUntilWithoutChat(_t, reconnected, TCP_ERROR, request)

			data, err := os.ReadFile(path)
			if err != nil {
				_t.Fatal(err)
			}
			count := 0
			for _, event := range lobby.activitySince(0).Events {
				if event.Kind == "lobby_chat" {
					count++
				}
			}
			if (phase == "first-process" && count != 1) || (phase != "first-process" && count != 0) {
				_t.Fatalf("live chat duplicates: %d", count)
			}
			if strings.Count(string(data), "\n") != 1 {
				_t.Fatal("retry appended duplicate records")
			}
		})
	}
}

// TestTCPChatSaveFailureDoesNotPublishは保存先を閉じて障害を再現し、未保存の投稿を配信せず成功ACKも返さないことを確認する。
func TestTCPChatSaveFailureDoesNotPublish(_t *testing.T) {
	store, err := OpenTCPChatStore(filepath.Join(_t.TempDir(), "chat.jsonl"))
	if err != nil {
		_t.Fatal(err)
	}
	_t.Cleanup(func() { store.Close() })
	config := DefaultTCPConfig()
	config.ChatStore = store
	lobby, _ := setup(_t, 2)
	address := StartTCPTest(_t, lobby, config)
	client := DialTCPTest(_t, address)
	client.Join(_t, lobby, "sender")
	// A storage outage must be observable as an error, with no success or chat push.
	store.Close()
	request := client.Send(_t, TCP_CHAT_SEND, TCPString(strings.Repeat("b", 32)), TCPString("must not publish"))
	for {
		frame := client.Read(_t)
		if frame.opcode == TCP_CHAT_ACK {
			_t.Fatal("storage failure acknowledged as success")
		}
		if frame.opcode == TCP_CHAT_MESSAGE {
			_t.Fatal("storage failure broadcast an uncommitted message")
		}
		if frame.opcode == TCP_ERROR {
			if frame.request == request {
				// A correlated explicit error is the required failure result.
				break
			}
		}
	}
}

// TestTCPChatRateLimitは連投が上限で拒否され、保存も配信もされないことを確認する。
func TestTCPChatRateLimit(_t *testing.T) {
	path := filepath.Join(_t.TempDir(), "chat.jsonl")
	store, err := OpenTCPChatStore(path)
	if err != nil {
		_t.Fatal(err)
	}
	_t.Cleanup(func() { store.Close() })
	config := DefaultTCPConfig()
	config.ChatStore = store
	lobby, _ := setup(_t, 2)
	address := StartTCPTest(_t, lobby, config)
	client := DialTCPTest(_t, address)
	client.Join(_t, lobby, "flood")

	// 上限までは保存される
	for index := 0; index < TCP_CHAT_LIMIT_PER_WINDOW; index++ {
		messageID := strings.Repeat(string(rune('a'+index)), 32)
		request := client.Send(_t, TCP_CHAT_SEND, TCPString(messageID), TCPString("message"))
		client.Until(_t, TCP_CHAT_ACK, request)
	}

	// 上限を超えた投稿は未保存の拒否になり、ACKも配信も来ない
	overMessageID := strings.Repeat("f", 32)
	request := client.Send(_t, TCP_CHAT_SEND, TCPString(overMessageID), TCPString("over the limit"))
	for {
		frame := client.Read(_t)
		if frame.opcode == TCP_CHAT_ACK {
			if frame.request == request {
				_t.Fatal("over-limit chat was acknowledged")
			}
		}
		if frame.opcode == TCP_CHAT_REJECTED {
			if frame.request == request {
				break
			}
		}
	}

	// 拒否後も同じ接続でロビー操作を続けられる
	readyRequest := client.Send(_t, TCP_SET_READY, []byte{1})
	client.Until(_t, TCP_READY_RESULT, readyRequest)

	data, err := os.ReadFile(path)
	if err != nil {
		_t.Fatal(err)
	}
	if strings.Count(string(data), "\n") != TCP_CHAT_LIMIT_PER_WINDOW {
		_t.Fatal("over-limit chat was saved")
	}
}

// TestTCPChatStoreArchiveLimitは追記量の上限を超える投稿を、隔離せずに拒否することを確認する。
func TestTCPChatStoreArchiveLimit(_t *testing.T) {
	store, err := OpenTCPChatStore(filepath.Join(_t.TempDir(), "chat.jsonl"))
	if err != nil {
		_t.Fatal(err)
	}
	_t.Cleanup(func() { store.Close() })

	record := TCPChatRecord{
		MessageID: strings.Repeat("a", 32), PlayerID: "1", Name: "name", Text: "text", UnixSeconds: 1,
	}

	// 1件目が入る大きさに上限を絞る
	store.maximumArchiveBytes = 200
	if _, err = store.Append(record); err != nil {
		_t.Fatal(err)
	}

	// 2件目は上限を超えるため拒否される
	record.MessageID = strings.Repeat("b", 32)
	if _, err = store.Append(record); err == nil {
		_t.Fatal("append beyond the archive limit succeeded")
	}
	if store.isQuarantined {
		_t.Fatal("a full archive must not quarantine the store")
	}

	// 上限が広がれば、同じストアで再び保存できる
	store.maximumArchiveBytes = 100000
	if _, err = store.Append(record); err != nil {
		_t.Fatal(err)
	}
}
