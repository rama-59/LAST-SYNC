// クライアントへのマップデータ転送を担当するファイル。

package server

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"sort"
	"strings"
	"unicode"

	"hkframework/battle/simulation"
)

// maxMapBytes は配布できるマップファイルの最大サイズ（byte）。
const maxMapBytes = 256 * 1024

// mapChunkBytes はマップ配布で1回に返す断片の大きさ（byte）。
const mapChunkBytes = 3072

// mapManifest はクライアントへ配布するマップの目録。
type mapManifest struct {
	Name        string   `json:"name"`        // マップ名。
	Size        int      `json:"size"`        // マップファイルのサイズ（byte）。
	SHA256      string   `json:"sha256"`      // マップファイルの SHA-256（16進）。
	Fingerprint string   `json:"fingerprint"` // マップの指紋（16進）。
	Models      []string `json:"models"`      // マップが参照するモデルファイルのパス一覧。
}

// mapTransferReply はマップ配布要求への応答。
type mapTransferReply struct {
	MatchID  string       `json:"match_id"`           // 対象の試合ID。
	Manifest *mapManifest `json:"manifest,omitempty"` // 目録（map-manifest 操作のときのみ）。
	Offset   int          `json:"offset"`             // 返した断片の開始位置（byte）。
	Data     []byte       `json:"data,omitempty"`     // マップファイルの断片（map-chunk 操作のときのみ）。
}

// SetMapSourceは起動時に一度だけ、実行中の世界と一致する元バイト列を固定する。
// クライアントからパスを受け取らず、後のファイル書換えを配信へ混ぜない。
func (server *Server) SetMapSource(data []byte, body simulation.PlayerBody) error {
	if len(data) == 0 || len(data) > maxMapBytes || server.mapSource != nil {
		return errors.New("invalid map distribution source")
	}
	world, err := simulation.ParseMap(data)
	if err != nil || len(world.Objects) == 0 || len(world.Objects) > 1024 || world.Fingerprint(body) != server.fingerprint {
		return errors.New("map source differs from loaded world")
	}
	if len(world.Name) > 96 || strings.IndexFunc(world.Name, unicode.IsControl) >= 0 {
		return errors.New("map display name is invalid")
	}
	models := make([]string, 0)
	seen := make(map[string]bool)
	for _, object := range world.Objects {
		if object.Type != 5 {
			continue
		}
		path := object.ModelPath
		if len(path) > 192 || !strings.HasPrefix(path, "Data/Models/") || strings.Contains(path, "\\") || strings.Contains(path, ":") || strings.Contains(path, "..") || strings.IndexFunc(path, unicode.IsControl) >= 0 {
			return errors.New("unsafe model reference")
		}
		if !seen[path] {
			models = append(models, path)
			seen[path] = true
		}
	}
	if len(models) > 16 {
		return errors.New("too many unique map models")
	}
	sort.Strings(models)
	hash := sha256.Sum256(data)
	server.mapSource = append([]byte(nil), data...)
	server.mapManifest = mapManifest{Name: world.Name, Size: len(data), SHA256: hex.EncodeToString(hash[:]), Fingerprint: fmt.Sprintf("%016x", server.fingerprint), Models: models}
	return nil
}

// mapTransferは割当て中の固定ソースだけを返し、パスや管理情報を配信しない。
func (server *Server) mapTransfer(command adminCommand) adminResult {
	if !server.managed || !server.admission.active || len(server.mapSource) == 0 {
		return adminError(503, "map source unavailable")
	}
	reply := &mapTransferReply{MatchID: server.admission.matchID}
	if command.operation == "map-manifest" {
		manifest := server.mapManifest
		reply.Manifest = &manifest
	} else {
		if command.offset < 0 || command.offset >= len(server.mapSource) {
			return adminError(400, "invalid map offset")
		}
		end := command.offset + mapChunkBytes
		if end > len(server.mapSource) {
			end = len(server.mapSource)
		}
		reply.Offset = command.offset
		reply.Data = server.mapSource[command.offset:end]
	}
	return adminResult{code: 200, transfer: reply}
}
