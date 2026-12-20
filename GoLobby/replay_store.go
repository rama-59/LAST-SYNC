// 終了済み試合をワーカー返却前に保存し、参加者の閲覧権とともに保持します。
package lobby

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"log"
	"os"
	"path/filepath"
	"strconv"
	"time"
)

const replayMaxBytes = 64 * 1024 * 1024
const replayArchiveChunkBytes = 65536
const replayClientChunkBytes = 61440

// replayArchive は永続化するサイズ・完全性・実参加者の閲覧権です。
type replayArchive struct {
	MatchID string          `json:"match_id"`
	Size    uint32          `json:"size"`
	SHA256  string          `json:"sha256"`
	Tokens  map[string]bool `json:"participant_hashes"`
}

// prepareReplayDirectory は設定された保存先の作成失敗を起動時に返します。
func prepareReplayDirectory(directory string) error {
	if directory == "" {
		return nil
	}
	return os.MkdirAll(directory, 0700)
}

// replayTokenHash は閲覧専用トークンの原文を保存せず照合できるようSHA-256へ変換します。
func replayTokenHash(token string) string {
	digest := sha256.Sum256([]byte(token))
	return hex.EncodeToString(digest[:])
}

// replayViewToken は戦闘参加券から閲覧専用の資格情報を導出します。
func replayViewToken(joinToken string) string {
	digest := sha256.Sum256([]byte("HKReplayView1:" + joinToken))
	return hex.EncodeToString(digest[:])[:32]
}

// replayMatchID は外部指定IDをファイル名として安全に使える短いASCIIへ制限します。
func replayMatchID(value string) bool {
	if len(value) < 1 || len(value) > 64 {
		return false
	}
	for _, c := range []byte(value) {
		if (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' {
			continue
		}
		return false
	}
	return true
}

// archiveReplay はRESET前に完全な記録を取得します。失敗は通知し、ワーカー返却を続行します。
func (l *Lobby) archiveReplay(worker Worker, matchID string, tokens map[string]bool) {
	if l.cfg.ReplayDirectory == "" || len(tokens) == 0 {
		return
	}
	admin, ok := worker.(interface {
		AdminForMatch(context.Context, string, string, string, []byte) (int, []byte, error)
	})
	if !ok {
		return
	}
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Minute)
	defer cancel()
	if err := saveReplayArchive(ctx, l.cfg.ReplayDirectory, matchID, tokens, admin.AdminForMatch); err != nil {
		log.Printf("[Replay] archive failed for match %s: %v", matchID, err)
	}
}

// saveReplayArchive は断片をディスクへ逐次保存し、ハッシュ確認後に目録を公開します。
func saveReplayArchive(ctx context.Context, directory, matchID string, tokens map[string]bool,
	request func(context.Context, string, string, string, []byte) (int, []byte, error)) error {
	if !replayMatchID(matchID) {
		return errors.New("invalid replay match ID")
	}
	code, body, err := request(ctx, matchID, "GET", "/v1/replay/manifest", nil)
	if err != nil {
		return err
	}
	if code == 404 || code == 409 {
		return nil
	} // 開始前の取消や記録対象外の試合です。
	if code != 200 || len(body) > 256*1024 {
		return errors.New("replay manifest unavailable")
	}
	var envelope struct {
		MatchID  string `json:"match_id"`
		Manifest *struct {
			Size      uint32 `json:"size"`
			SHA256    string `json:"sha256"`
			ChunkSize uint32 `json:"chunk_size"`
		} `json:"manifest"`
	}
	if json.Unmarshal(body, &envelope) != nil || envelope.MatchID != matchID || envelope.Manifest == nil {
		return errors.New("invalid replay manifest")
	}
	manifest := envelope.Manifest
	if manifest.Size == 0 || manifest.Size > replayMaxBytes || !hexToken(manifest.SHA256, 64) || manifest.ChunkSize != replayArchiveChunkBytes {
		return errors.New("invalid replay size, hash or chunk size")
	}
	file, err := os.CreateTemp(directory, ".replay-data-*")
	if err != nil {
		return err
	}
	defer os.Remove(file.Name())
	defer file.Close()
	hash := sha256.New()
	writer := io.MultiWriter(file, hash)
	for offset := uint32(0); offset < manifest.Size; {
		if err = ctx.Err(); err != nil {
			return err
		}
		code, body, err = request(ctx, matchID, "GET", "/v1/replay/chunk/"+strconv.FormatUint(uint64(offset), 10), nil)
		if err != nil {
			return err
		}
		var chunk struct {
			MatchID string `json:"match_id"`
			Offset  uint32 `json:"offset"`
			Data    []byte `json:"data"`
		}
		wanted := min(uint32(replayArchiveChunkBytes), manifest.Size-offset)
		if code != 200 || len(body) > 128*1024 || json.Unmarshal(body, &chunk) != nil || chunk.MatchID != matchID || chunk.Offset != offset || len(chunk.Data) != int(wanted) {
			return errors.New("invalid replay chunk")
		}
		if _, err = writer.Write(chunk.Data); err != nil {
			return err
		}
		offset += wanted
	}
	if hex.EncodeToString(hash.Sum(nil)) != manifest.SHA256 {
		return errors.New("replay hash mismatch")
	}
	if err = file.Sync(); err != nil {
		return err
	}
	if err = file.Close(); err != nil {
		return err
	}
	archivePath := filepath.Join(directory, matchID+".hkreplay")
	if err = os.Rename(file.Name(), archivePath); err != nil {
		return err
	}
	metadata, err := json.Marshal(replayArchive{MatchID: matchID, Size: manifest.Size, SHA256: manifest.SHA256, Tokens: tokens})
	if err != nil {
		return err
	}
	index, err := os.CreateTemp(directory, ".replay-index-*")
	if err != nil {
		return err
	}
	defer os.Remove(index.Name())
	defer index.Close()
	if _, err = index.Write(metadata); err != nil {
		return err
	}
	if err = index.Sync(); err != nil {
		return err
	}
	if err = index.Close(); err != nil {
		return err
	}
	return os.Rename(index.Name(), filepath.Join(directory, matchID+".json"))
}

// openReplayArchive は閲覧専用トークンのハッシュを確認し、完全なサイズの記録だけを開きます。
func openReplayArchive(directory, matchID, token string) (*os.File, replayArchive, error) {
	var metadata replayArchive
	if directory == "" || !replayMatchID(matchID) || !hexToken(token, 32) {
		return nil, metadata, errors.New("replay unavailable")
	}
	index, err := os.Open(filepath.Join(directory, matchID+".json"))
	if err != nil {
		return nil, metadata, err
	}
	body, err := io.ReadAll(io.LimitReader(index, 128*1024+1))
	index.Close()
	if err != nil || len(body) > 128*1024 || json.Unmarshal(body, &metadata) != nil || metadata.MatchID != matchID || metadata.Size == 0 || metadata.Size > replayMaxBytes || !hexToken(metadata.SHA256, 64) || !metadata.Tokens[replayTokenHash(token)] {
		return nil, metadata, errors.New("replay unavailable")
	}
	file, err := os.Open(filepath.Join(directory, matchID+".hkreplay"))
	if err != nil {
		return nil, metadata, err
	}
	info, err := file.Stat()
	if err != nil || !info.Mode().IsRegular() || info.Size() != int64(metadata.Size) {
		file.Close()
		return nil, metadata, errors.New("replay file unavailable")
	}
	return file, metadata, nil
}
