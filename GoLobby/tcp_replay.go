// 閲覧専用トークンを照合し、終了済みリプレイを上限付きの断片で配信します。
package lobby

import (
	"encoding/binary"
	"time"
)

// handleReplay は新しいロビー接続でも保存済みの閲覧専用トークンで読み取れる要求を処理します。
func (peer *tcpPeer) handleReplay(opcode byte, requestID uint32, reader *tcpReader) bool {
	matchID := reader.String()
	token := reader.String()
	offset := uint32(0)
	if opcode == TCP_REPLAY_CHUNK_REQUEST {
		if len(reader.data) != 4 {
			return false
		}
		offset = binary.BigEndian.Uint32(reader.data)
		reader.data = nil
	}
	if !reader.IsDone() || !replayMatchID(matchID) || !hexToken(token, 32) || offset >= replayMaxBytes || offset%replayClientChunkBytes != 0 {
		return false
	}
	// LAN上の正常な連続取得も切断せず、読み取りの頻度を接続ごとに制限します。
	if delay := time.Until(peer.nextReplayRead); delay > 0 {
		timer := time.NewTimer(delay)
		defer timer.Stop()
		select {
		case <-timer.C:
		case <-peer.closedSignal:
			return false
		}
	}
	peer.nextReplayRead = time.Now().Add(8 * time.Millisecond)
	fail := func() bool {
		peer.Send(TCPPacket(TCP_REPLAY_ERROR, requestID, TCPString("Replay unavailable. The match may still be recording or saving.")))
		return true
	}
	lobby := peer.server.lobby
	lobby.mu.Lock()
	isJoined := lobby.sessions[peer.sessionToken] != nil
	directory := lobby.cfg.ReplayDirectory
	lobby.mu.Unlock()
	if !isJoined {
		return false
	}
	file, metadata, err := openReplayArchive(directory, matchID, token)
	if err != nil {
		return fail()
	}
	defer file.Close()
	if opcode == TCP_REPLAY_MANIFEST_REQUEST {
		header := make([]byte, 4)
		binary.BigEndian.PutUint32(header, metadata.Size)
		peer.Send(TCPPacket(TCP_REPLAY_MANIFEST, requestID, TCPString(matchID), TCPString(metadata.SHA256), header))
		return true
	}
	if offset >= metadata.Size {
		return fail()
	}
	data := make([]byte, min(uint32(replayClientChunkBytes), metadata.Size-offset))
	if _, err = file.ReadAt(data, int64(offset)); err != nil {
		return fail()
	}
	header := make([]byte, 4)
	binary.BigEndian.PutUint32(header, offset)
	peer.Send(TCPPacket(TCP_REPLAY_CHUNK, requestID, TCPString(matchID), header, data))
	return true
}
