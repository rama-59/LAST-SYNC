// リプレイ保存の完全性、参加券による閲覧権とTCP再接続後の配信を検証します。
package lobby

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"
)

// replayTestSource は実際の管理応答と同じ形式で複数断片を返します。
type replayTestSource struct {
	data        []byte
	corrupt     bool
	wrongMatch  bool
	wrongOffset bool
	fail        bool
}

// request は取得位置と応答の完全性を切り替えられる試合ワーカーを再現します。
func (source replayTestSource) request(_ context.Context, matchID, method, path string, _ []byte) (int, []byte, error) {
	if source.fail {
		return 0, nil, errors.New("worker unavailable")
	}
	if method != "GET" {
		return 400, nil, nil
	}
	if source.wrongMatch {
		matchID = "another-match"
	}
	var response any
	if path == "/v1/replay/manifest" {
		digest := sha256.Sum256(source.data)
		response = map[string]any{"match_id": matchID, "manifest": map[string]any{"size": len(source.data), "sha256": hex.EncodeToString(digest[:]), "chunk_size": replayArchiveChunkBytes}}
	} else {
		offset, err := strconv.Atoi(strings.TrimPrefix(path, "/v1/replay/chunk/"))
		if err != nil || offset < 0 || offset >= len(source.data) || offset%replayArchiveChunkBytes != 0 {
			return 400, nil, nil
		}
		data := append([]byte(nil), source.data[offset:min(offset+replayArchiveChunkBytes, len(source.data))]...)
		if source.corrupt {
			data[0] ^= 1
		}
		if source.wrongOffset {
			offset++
		}
		response = map[string]any{"match_id": matchID, "offset": offset, "data": data}
	}
	body, err := json.Marshal(response)
	return 200, body, err
}

// TestReplayArchiveRestartAndTCPAuthorization は新しいロビーから閲覧専用トークンで全断片を取得できることを確認します。
func TestReplayArchiveRestartAndTCPAuthorization(t *testing.T) {
	directory := t.TempDir()
	joinToken := strings.Repeat("a", 32)
	token := replayViewToken(joinToken)
	if token != "db238f591571f0f769e29a0bc6868ccc" || replayViewToken("00112233445566778899aabbccddeeff") != "8cbfa159363af68f4d221b6f8828507d" {
		t.Fatal("view credential derivation changed")
	}
	data := bytes.Repeat([]byte("replay"), 25000)
	source := replayTestSource{data: data}
	if err := saveReplayArchive(context.Background(), directory, "match-1", map[string]bool{replayTokenHash(token): true}, source.request); err != nil {
		t.Fatal(err)
	}
	index, err := os.ReadFile(filepath.Join(directory, "match-1.json"))
	if err != nil || bytes.Contains(index, []byte(token)) {
		t.Fatal("raw credential stored", err)
	}
	// 保存後に新しいロビーを作り、元のセッションを一切保持しない場合を再現します。
	lobby := &Lobby{cfg: Config{ReplayDirectory: directory}, sessions: map[string]*session{"new-session": {}}}
	peer := &tcpPeer{server: &TCPServer{lobby: lobby}, sessionToken: "new-session", sendQueue: make(chan []byte, 8), closedSignal: make(chan struct{})}
	request := func(opcode byte, credential string, offset uint32) []byte {
		payload := append(TCPString("match-1"), TCPString(credential)...)
		if opcode == TCP_REPLAY_CHUNK_REQUEST {
			payload = append(payload, TCPUint32(offset)...)
		}
		if !peer.Handle(TCPPacket(opcode, 1, payload)[4:]) {
			t.Fatal("request rejected")
		}
		return <-peer.sendQueue
	}
	packet := request(TCP_REPLAY_MANIFEST_REQUEST, token, 0)
	if packet[4] != TCP_REPLAY_MANIFEST {
		t.Fatal("manifest unavailable")
	}
	reader := tcpReader{data: packet[9:]}
	if reader.String() != "match-1" || len(reader.String()) != 64 || len(reader.data) != 4 || binary.BigEndian.Uint32(reader.data) != uint32(len(data)) {
		t.Fatal("invalid manifest")
	}
	var received []byte
	for offset := 0; offset < len(data); offset += replayClientChunkBytes {
		packet = request(TCP_REPLAY_CHUNK_REQUEST, token, uint32(offset))
		if packet[4] != TCP_REPLAY_CHUNK || len(packet) > TCP_MAX_FRAME+4 {
			t.Fatal("invalid chunk frame")
		}
		reader = tcpReader{data: packet[9:]}
		if reader.String() != "match-1" || len(reader.data) < 4 || binary.BigEndian.Uint32(reader.data) != uint32(offset) {
			t.Fatal("invalid chunk offset")
		}
		received = append(received, reader.data[4:]...)
	}
	if !bytes.Equal(received, data) {
		t.Fatal("download changed replay")
	}
	// 高速なLAN上で128断片以上を連続取得しても、切断せず配信を継続します。
	for index := 0; index < 130; index++ {
		if request(TCP_REPLAY_CHUNK_REQUEST, token, 0)[4] != TCP_REPLAY_CHUNK {
			t.Fatal("normal bulk download interrupted")
		}
	}
	if request(TCP_REPLAY_MANIFEST_REQUEST, strings.Repeat("b", 32), 0)[4] != TCP_REPLAY_ERROR {
		t.Fatal("nonparticipant accessed replay")
	}
	if request(TCP_REPLAY_MANIFEST_REQUEST, joinToken, 0)[4] != TCP_REPLAY_ERROR {
		t.Fatal("battle admission credential authorized replay")
	}
	if request(TCP_REPLAY_CHUNK_REQUEST, token, uint32(3*replayClientChunkBytes))[4] != TCP_REPLAY_ERROR {
		t.Fatal("out of range read")
	}
	malformed := TCPPacket(TCP_REPLAY_CHUNK_REQUEST, 1, TCPString("match-1"), TCPString(token), TCPUint32(1))
	if peer.Handle(malformed[4:]) {
		t.Fatal("unaligned offset")
	}
	malformed = TCPPacket(TCP_REPLAY_MANIFEST_REQUEST, 1, TCPString("../match-1"), TCPString(token))
	if peer.Handle(malformed[4:]) {
		t.Fatal("path traversal")
	}
	peer.sessionToken = ""
	if peer.Handle(TCPPacket(TCP_REPLAY_MANIFEST_REQUEST, 1, TCPString("match-1"), TCPString(token))[4:]) {
		t.Fatal("unjoined access")
	}
	peer.sessionToken = "new-session"
	peer.nextReplayRead = time.Now().Add(time.Hour)
	close(peer.closedSignal)
	if peer.Handle(TCPPacket(TCP_REPLAY_MANIFEST_REQUEST, 1, TCPString("match-1"), TCPString(token))[4:]) {
		t.Fatal("closed connection ignored during pacing")
	}
}

// TestReplayArchiveRejectsPartialAndCorruptData は失敗した取得を目録へ公開しないことを確認します。
func TestReplayArchiveRejectsPartialAndCorruptData(t *testing.T) {
	for name, source := range map[string]replayTestSource{
		"hash":   {data: []byte("data"), corrupt: true},
		"match":  {data: []byte("data"), wrongMatch: true},
		"offset": {data: []byte("data"), wrongOffset: true},
		"worker": {data: []byte("data"), fail: true},
	} {
		t.Run(name, func(t *testing.T) {
			directory := t.TempDir()
			if err := saveReplayArchive(context.Background(), directory, "match-1", map[string]bool{}, source.request); err == nil {
				t.Fatal("bad archive accepted")
			}
			entries, err := os.ReadDir(directory)
			if err != nil || len(entries) != 0 {
				t.Fatal("partial archive published", err)
			}
		})
	}
}

// TestReplayArchivePreservesJoinedCredentialsAfterLeave は参加履歴を現在の所属から独立させることを確認します。
func TestReplayArchivePreservesJoinedCredentialsAfterLeave(t *testing.T) {
	lobby, provider := setup(t, 2)
	a, b := sessionToken(t, lobby), sessionToken(t, lobby)
	_ = lobby.Ready(a)
	_ = lobby.Ready(b)
	spec := receiveSpec(t, provider)
	provider.gate <- nil
	stateIs(t, lobby, a, "assigned")
	lobby.mu.Lock()
	participant := lobby.sessions[a].member
	token := lobby.sessions[a].join
	lobby.mu.Unlock()
	lobby.handle(Event{MatchID: spec.MatchID, Kind: "JOIN", MemberID: participant})
	lobby.handle(Event{MatchID: spec.MatchID, Kind: "START"})
	if err := lobby.Leave(a); err != nil {
		t.Fatal(err)
	}
	lobby.mu.Lock()
	defer lobby.mu.Unlock()
	match := lobby.matches[spec.MatchID]
	if match == nil || match.members[participant] != nil || !match.replayTokens[replayTokenHash(replayViewToken(token))] || match.replayTokens[replayTokenHash(token)] || len(match.replayTokens) != 1 {
		t.Fatal("joined credential lost or unjoined credential granted")
	}
}

// replayReleaseWorker は転送開始を停止して、保存中のロビー操作と返却順を検証します。
type replayReleaseWorker struct {
	fakeWorker
	source  replayTestSource
	started chan struct{}
	proceed chan struct{}
}

// AdminForMatch は最初の目録取得だけをテストから再開させます。
func (worker *replayReleaseWorker) AdminForMatch(ctx context.Context, matchID, method, path string, body []byte) (int, []byte, error) {
	if path == "/v1/replay/manifest" {
		close(worker.started)
		select {
		case <-worker.proceed:
		case <-ctx.Done():
			return 0, nil, ctx.Err()
		}
	}
	return worker.source.request(ctx, matchID, method, path, body)
}

// replayReleaseProvider はRESET相当の返却時点に記録が公開済みかを検査します。
type replayReleaseProvider struct {
	*fakeProvider
	directory string
	token     string
	released  chan bool
}

// Release はワーカーを破棄してよい時点で完全な記録が保存済みであることを返します。
func (provider *replayReleaseProvider) Release(context.Context, Worker) error {
	file, _, err := openReplayArchive(provider.directory, "match-1", provider.token)
	if file != nil {
		file.Close()
	}
	provider.released <- err == nil
	return nil
}

// TestReplayArchiveCompletesBeforeWorkerRelease は保存中の枠保持とRESET前の永続化を確認します。
func TestReplayArchiveCompletesBeforeWorkerRelease(t *testing.T) {
	directory := t.TempDir()
	token := strings.Repeat("a", 32)
	provider := &replayReleaseProvider{directory: directory, token: token, released: make(chan bool, 1)}
	worker := &replayReleaseWorker{source: replayTestSource{data: []byte("complete replay")}, started: make(chan struct{}), proceed: make(chan struct{})}
	lobby := &Lobby{cfg: Config{ReplayDirectory: directory, CommandTimeout: time.Second}, provider: provider, closed: true}
	lobby.mu.Lock()
	lobby.releaseLocked(worker, "match-1", map[string]bool{replayTokenHash(token): true})
	if lobby.replaySaving != 1 {
		t.Fatal("saving worker not reserved")
	}
	lobby.mu.Unlock()
	select {
	case <-worker.started:
	case <-time.After(time.Second):
		t.Fatal("archive did not start")
	}
	// ディスク・ワーカー応答待ちの間も、ロビーの共有状態は操作できます。
	lobby.mu.Lock()
	lobby.mu.Unlock()
	select {
	case <-provider.released:
		t.Fatal("released before archive")
	default:
	}
	close(worker.proceed)
	lobby.wg.Wait()
	if !<-provider.released || lobby.replaySaving != 0 {
		t.Fatal("release order or slot accounting")
	}
}
