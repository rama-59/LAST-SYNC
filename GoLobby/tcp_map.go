// クライアントへのマップデータの中継と範囲検証を担当するファイル。

package lobby

import (
	"context"
	"encoding/binary"
	"encoding/json"
	"strconv"
	"strings"
	"sync"
	"time"
)

// mapRelayCache はワーカーから取得したマップ配布応答の試合単位のキャッシュ。
type mapRelayCache struct {
	mu          sync.Mutex        // 以下を保護する。
	responses   map[string][]byte // 要求パス→ワーカーの応答本文。
	failedUntil time.Time         // ワーカーへの取得が失敗した後、再試行を控える期限。
}

// isChunkOffsetAllowedはmuを保持して呼ぶ。サイズ不明時はworkerの検証に委ねる。
func (cache *mapRelayCache) isChunkOffsetAllowed(path string) bool {
	if !strings.HasPrefix(path, "/v1/map/chunk/") {
		return true
	}
	manifestBody := cache.responses["/v1/map/manifest"]
	if manifestBody == nil {
		return true
	}
	var response struct {
		Manifest *struct {
			Size uint32 `json:"size"`
		} `json:"manifest"`
	}
	if json.Unmarshal(manifestBody, &response) != nil {
		return true
	}
	if response.Manifest == nil {
		return true
	}

	offset, err := strconv.ParseUint(strings.TrimPrefix(path, "/v1/map/chunk/"), 10, 32)
	if err != nil {
		return false // 読み出し位置が数値として読めない。
	}
	return offset < uint64(response.Manifest.Size)
}

// fetchは同じ試合のマニフェストと整列済みチャンクを一度だけworkerから取得する。
// 最大87応答だけを保持し、悪意のある繰返し要求で管理SSHを占有させない。
func (cache *mapRelayCache) fetch(ctx context.Context, worker interface {
	AdminForMatch(context.Context, string, string, string, []byte) (int, []byte, error)
}, matchID, path string) (int, []byte, error) {
	cache.mu.Lock()
	defer cache.mu.Unlock()
	if err := ctx.Err(); err != nil {
		return 504, nil, err
	}
	if body, ok := cache.responses[path]; ok {
		return 200, body, nil
	}
	// 共有マニフェストの実サイズが判明していれば、要求者の範囲外offsetをworkerへ送らない。
	if !cache.isChunkOffsetAllowed(path) {
		return 400, nil, nil
	}
	if time.Now().Before(cache.failedUntil) {
		return 503, nil, nil
	}
	code, body, err := worker.AdminForMatch(ctx, matchID, "GET", path, nil)
	if err == nil {
		if code >= 400 {
			if code < 500 {
				// 要求者だけのエラーで、他の参加者の未取得チャンクを止めない。
				return code, body, nil
			}
		}
		if code == 200 {
			if len(body) <= 16384 {
				if cache.responses == nil {
					cache.responses = make(map[string][]byte)
				}
				cache.responses[path] = append([]byte(nil), body...)
				return code, body, nil
			}
		}
	}
	cache.failedUntil = time.Now().Add(2 * time.Second)
	return code, body, err
}

// handleMapは現在割当てられたworkerへ読み取りだけを中継する。外部パス指定は受け付けない。
func (peer *tcpPeer) handleMap(opcode byte, requestID uint32, reader *tcpReader) bool {
	matchID := reader.String()
	offset := uint32(0)
	if opcode == TCP_MAP_CHUNK_REQUEST {
		if len(reader.data) != 4 {
			return false // 断片要求の本文は読み出し位置4Bだけでなければならない。接続を切る。
		}
		offset = binary.BigEndian.Uint32(reader.data)
		reader.data = nil
	}
	if !reader.IsDone() || len(matchID) > 64 || offset >= 256*1024 || offset%3072 != 0 {
		return false // 形式不正・試合IDが長すぎる・位置が範囲外か断片境界でない。接続を切る。
	}
	if time.Since(peer.mapWindow) >= time.Second {
		peer.mapWindow = time.Now()
		peer.mapRequests = 0
	}
	peer.mapRequests++
	if peer.mapRequests > 128 {
		return false // 配布要求が多すぎる。接続を切る。
	}
	fail := func() bool {
		peer.Send(TCPPacket(TCP_MAP_ERROR, requestID, TCPString("マップを取得できません。再参加してください。")))
		return true
	}
	l := peer.server.lobby
	l.mu.Lock()
	session := l.sessions[peer.sessionToken]
	var selected Worker
	var cache *mapRelayCache
	if session != nil && session.match == matchID {
		if match := l.matches[matchID]; match != nil && match.members[session.member] != nil {
			selected = match.worker
			if match.mapCache == nil {
				match.mapCache = &mapRelayCache{}
			}
			cache = match.mapCache
		}
	}
	l.mu.Unlock()
	worker, ok := selected.(interface {
		AdminForMatch(context.Context, string, string, string, []byte) (int, []byte, error)
	})
	if !ok {
		return fail()
	}
	path := "/v1/map/manifest"
	if opcode == TCP_MAP_CHUNK_REQUEST {
		path = "/v1/map/chunk/" + strconv.FormatUint(uint64(offset), 10)
	}
	ctx, cancel := context.WithTimeout(peer.server.connectionContext, 2*time.Second)
	defer cancel()
	code, body, err := cache.fetch(ctx, worker, matchID, path)
	if err != nil || code != 200 || len(body) > 16384 {
		return fail()
	}
	var response struct {
		MatchID  string `json:"match_id"`
		Manifest *struct {
			Name        string   `json:"name"`
			Size        int      `json:"size"`
			SHA256      string   `json:"sha256"`
			Fingerprint string   `json:"fingerprint"`
			Models      []string `json:"models"`
		} `json:"manifest"`
		Offset uint32 `json:"offset"`
		Data   []byte `json:"data"`
	}
	if json.Unmarshal(body, &response) != nil || response.MatchID != matchID {
		return fail()
	}
	l.mu.Lock()
	session = l.sessions[peer.sessionToken]
	current := session != nil && session.match == matchID && l.matches[matchID] != nil
	l.mu.Unlock()
	if !current {
		return fail()
	}
	var packet []byte
	if opcode == TCP_MAP_MANIFEST_REQUEST {
		manifest := response.Manifest
		if manifest == nil || !ValidTCPText(manifest.Name, 96) || manifest.Size < 1 || manifest.Size > 256*1024 || !hexToken(manifest.SHA256, 64) || !hexToken(manifest.Fingerprint, 16) || len(manifest.Models) > 16 {
			return fail()
		}
		fingerprint, err := strconv.ParseUint(manifest.Fingerprint, 16, 64)
		if err != nil || fingerprint == 0 {
			return fail()
		}
		header := make([]byte, 14)
		binary.BigEndian.PutUint32(header, uint32(manifest.Size))
		binary.BigEndian.PutUint64(header[4:], fingerprint)
		binary.BigEndian.PutUint16(header[12:], uint16(len(manifest.Models)))
		payload := append(TCPString(matchID), TCPString(manifest.Name)...)
		payload = append(payload, TCPString(manifest.SHA256)...)
		payload = append(payload, header...)
		for _, model := range manifest.Models {
			if !ValidTCPText(model, 192) {
				return fail()
			}
			payload = append(payload, TCPString(model)...)
		}
		packet = TCPPacket(TCP_MAP_MANIFEST, requestID, payload)
	} else {
		if response.Offset != offset || len(response.Data) == 0 || len(response.Data) > 3072 || int(offset)+len(response.Data) > 256*1024 {
			return fail()
		}
		header := make([]byte, 4)
		binary.BigEndian.PutUint32(header, offset)
		packet = TCPPacket(TCP_MAP_CHUNK, requestID, TCPString(matchID), header, response.Data)
	}
	if len(packet) > TCP_MAX_FRAME+4 {
		return fail()
	}
	peer.Send(packet)
	return true
}
