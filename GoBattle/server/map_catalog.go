// 使用可能なマップの読込と選択を担当するファイル。

package server

import (
	"encoding/json"
	"errors"
	"fmt"
	"hkframework/battle/simulation"
	"io"
	"os"
	"path/filepath"
)

type activeMap struct {
	allowedModes [6]bool // カタログに明示された対応形式。添字0は従来のReady用。
	field        *simulation.Field
	mapData      simulation.MapData
	fingerprint  uint64
	spawns       []simulation.MapObject
	mapSource    []byte
	mapManifest  mapManifest
}

// LoadMapCatalog は全マップの内容と衝突情報を起動前に検証・保持する。
// 外部から受け取るのはIDだけで、起動後のファイル変更を試合へ混ぜない。
func (s *Server) LoadMapCatalog(path string, body simulation.PlayerBody) error {
	if s.connection != nil || s.mapCatalog != nil {
		return errors.New("catalog already initialized")
	}
	f, err := os.Open(path)
	if err != nil {
		return err
	}
	defer f.Close()
	var entries []struct {
		Modes []int  `json:"modes"`
		ID    string `json:"id"`
		Label string `json:"label"`
		Path  string `json:"path"`
	}
	d := json.NewDecoder(io.LimitReader(f, 32769))
	d.DisallowUnknownFields()
	if d.Decode(&entries) != nil || d.Decode(new(any)) != io.EOF || len(entries) == 0 || len(entries) > 32 {
		return errors.New("invalid map catalog")
	}
	// 全マップの準備に成功するまで、サーバー本体のカタログは更新しない。
	catalog := make(map[string]*Server)
	for _, e := range entries {
		if !identifier(e.ID) || catalog[e.ID] != nil || e.Path == "" {
			return errors.New("invalid map catalog entry")
		}
		source := e.Path
		// 相対パスはプロセスの作業ディレクトリではなくカタログの位置を基準にする。
		if !filepath.IsAbs(source) {
			source = filepath.Join(filepath.Dir(path), source)
		}
		file, err := os.Open(source)
		if err != nil {
			return err
		}
		data, err := io.ReadAll(io.LimitReader(file, maxMapBytes+1))
		file.Close()
		if err != nil {
			return err
		}
		// 配布する元データと、サーバーが判定に使うマップを同じ内容から用意する。
		world, err := simulation.ParseMap(data)
		if err != nil {
			return err
		}
		candidate, err := New(world, body, s.maxPlayers, 0, s.settings)
		if err != nil {
			return err
		}
		if err = candidate.SetMapSource(data, body); err != nil {
			return err
		}
		// 旧カタログの固定マップには実在する出現地点の範囲だけを割り当てる。
		if e.Modes == nil {
			switch e.ID {
			case "copper-yard":
				e.Modes = []int{1, 2, 3}
			case "copper-basin-100":
				e.Modes = []int{5}
			}
		}
		for _, m := range e.Modes {
			if m < 1 || m > 5 || candidate.allowedModes[m] {
				return fmt.Errorf("invalid game mode for map %s", e.ID)
			}
			candidate.allowedModes[m] = true
			if !candidate.supportsMode(matchMode(m)) {
				return fmt.Errorf("map %s has unsafe or insufficient spawns for mode %d", e.ID, m)
			}
		}
		catalog[e.ID] = candidate
	}
	s.mapCatalog = catalog
	return nil
}

// selectMap は待機中で参加者のいないワーカーだけを切り替える。呼び出し元でprepareを事前検証する。
func (s *Server) selectMap(id string) bool {
	candidate := s.mapCatalog[id]
	if candidate == nil || s.admission.active || len(s.sessions) != 0 || len(s.players) != 0 {
		return false // 未登録のマップID、または試合準備中・参加者がいるため切り替えられない。
	}
	s.applyMap(candidate.activeMap)
	return true
}

// applyMap はスポーン順と古い命中履歴をマップの切り替えと同時に初期化する。
func (s *Server) applyMap(world activeMap) {
	s.activeMap = world
	s.nextSpawn = 0
	s.nextRespawn = 0
	s.nextObjectID = uint32(len(s.mapData.Objects)) + 1
	s.history = simulation.History{}
}
