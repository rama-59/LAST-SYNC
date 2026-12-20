// TCP チャットの送信制限、保存と配信を担当するファイル。

// ロビーチャットを検証済みセッションに結び付け、永続保存・配信・受領応答の順に処理する。
package lobby

import "time"

// 投稿1件ごとにfsyncするため、連投はディスクI/Oと全員共通のchatMutexを占有する。
// 接続ごとと送信元IPごとに、一定時間あたりの投稿回数を制限する。
const TCP_CHAT_WINDOW = 5 * time.Second

// TCP_CHAT_LIMIT_PER_WINDOW は1つの窓（TCP_CHAT_WINDOW）内に許すチャット投稿数。
const TCP_CHAT_LIMIT_PER_WINDOW = 5

// tcpChatWindow はチャット連投制限の時間窓。
type tcpChatWindow struct {
	start time.Time // 窓の開始時刻。
	count int       // 窓内の投稿数。
}

// AllowIPChatは再接続でも同じIPの窓を引き継ぐ。切断時には窓を消さない。
func (_server *TCPServer) AllowIPChat(_sourceIP string, _now time.Time) bool {
	_server.connectionMutex.Lock()
	defer _server.connectionMutex.Unlock()
	// 接続元を入れ替え続けても履歴を無限に保持しない。掃除は5秒に一度だけ行う。
	if _now.Sub(_server.chatWindowCleanup) >= TCP_CHAT_WINDOW {
		for sourceIP, window := range _server.ipChatWindows {
			if _now.Sub(window.start) >= TCP_CHAT_WINDOW {
				delete(_server.ipChatWindows, sourceIP)
			}
		}
		_server.chatWindowCleanup = _now
	}
	window, exists := _server.ipChatWindows[_sourceIP]
	if !exists {
		if len(_server.ipChatWindows) >= _server.config.MaxConnections {
			return false // 追跡できる IP 数の上限に達しているので、新しい IP の投稿は受け付けない。
		}
	}
	if _now.Sub(window.start) >= TCP_CHAT_WINDOW {
		window = tcpChatWindow{start: _now}
	}
	if window.count >= TCP_CHAT_LIMIT_PER_WINDOW {
		return false // この IP は窓内の投稿数の上限に達している。
	}
	window.count++
	_server.ipChatWindows[_sourceIP] = window
	return true
}

// AllowChatはこの接続がいまチャットを投稿してよいかを返す。許可した場合だけ回数を数える。
// 受信処理のgoroutineだけが呼ぶため、ロックは不要。
func (_peer *tcpPeer) AllowChat(_now time.Time) bool {
	// 窓の外（最初の投稿、または窓の長さ以上空いた投稿）なら数え直す
	isWindowExpired := _now.Sub(_peer.chatWindowStart) >= TCP_CHAT_WINDOW
	if isWindowExpired {
		_peer.chatWindowStart = _now
		_peer.chatCount = 0
	}

	// 窓の中で上限に達していたら拒否する
	if _peer.chatCount >= TCP_CHAT_LIMIT_PER_WINDOW {
		return false
	}

	_peer.chatCount++
	return true
}

// SaveAndBroadcastChatは投稿同士の保存・配信順をchatMutexで揃える。
// ディスクI/O待ちではLobby.muを解放し、Readyやワーカー通知の処理を止めない。
func (_server *TCPServer) SaveAndBroadcastChat(_peer *tcpPeer, _requestID uint32, _messageID, _text string) {
	// 連投は保存・配信より前に断る。他の参加者のチャットがディスク待ちで詰まるのを防ぐ。
	if !_peer.AllowChat(time.Now()) {
		_peer.Send(TCPPacket(TCP_CHAT_REJECTED, _requestID, TCPString(_messageID), TCPString("Chat rate limit exceeded.")))
		return
	}
	if !_server.AllowIPChat(_peer.sourceIP, time.Now()) {
		_peer.Send(TCPPacket(TCP_CHAT_REJECTED, _requestID, TCPString(_messageID), TCPString("Chat rate limit exceeded.")))
		return
	}

	_server.chatMutex.Lock()
	defer _server.chatMutex.Unlock()

	_lobby := _server.lobby
	_lobby.mu.Lock()
	sender := _lobby.sessions[_peer.sessionToken]
	if sender == nil {
		_lobby.mu.Unlock()
		// 退出済みセッションにはロビーチャットの投稿権限がない。
		_peer.Send(TCPPacket(TCP_CHAT_REJECTED, _requestID, TCPString(_messageID), TCPString("Chat session unavailable.")))
		return
	}
	if sender.isTransferred {
		_lobby.mu.Unlock()
		// 戦闘移行済みの接続はロビー参加者として投稿できない。
		_peer.Send(TCPPacket(TCP_CHAT_REJECTED, _requestID, TCPString(_messageID), TCPString("Chat session unavailable.")))
		return
	}

	record := TCPChatRecord{
		MessageID: _messageID, PlayerID: sender.playerID, Name: sender.name,
		Text: _text, UnixSeconds: time.Now().Unix(),
	}
	_lobby.mu.Unlock()

	isDuplicate, err := _server.config.ChatStore.Append(record)
	if err != nil {
		// 保存に失敗したか結果が不確定なため、配信も成功ACKも行わない。
		_peer.Send(TCPPacket(TCP_ERROR, _requestID, TCPString("Chat save failed. Reconnect and retry after server recovery.")))
		return
	}

	if !isDuplicate {
		// 新たに保存を確定した投稿だけを配信する。保存済み投稿の再送では、
		// 送信者にも他の参加者にも過去の本文を配信し直さない。
		packet := TCPPacket(TCP_CHAT_MESSAGE, 0, TCPUint32(uint32(record.UnixSeconds)), TCPString(record.Name), TCPString(record.Text))
		_lobby.mu.Lock()
		_lobby.recordLocked("lobby_chat", sender, "", record.Text, nil)
		for _, recipient := range _lobby.sessions {
			if recipient.peer == nil {
				// HTTPセッションやTCP切断者には配信先の接続がない。
				continue
			}
			if recipient.isTransferred {
				// 戦闘移行済みの参加者にはロビーチャットを配信しない。
				continue
			}
			recipient.peer.Send(packet)
		}
		_lobby.mu.Unlock()
	}

	// 受領ACKには今回の投稿IDだけを返す。保存済み本文や過去の付随情報は返さない。
	_peer.Send(TCPPacket(TCP_CHAT_ACK, _requestID, TCPString(_messageID)))
}
