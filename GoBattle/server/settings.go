// サーバー設定の既定値、読込と検証を担当するファイル。

package server

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"math"
	"os"

	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
)

// Settings は起動時に確定する。実行中のファイル変更は読み直さない。
type Settings struct {
	SnapshotIntervalTicks      uint32  `json:"snapshot_interval_ticks"`       // スナップショットを送る間隔（Tick、1〜60）。
	RemoteInterpolationDelayMS uint32  `json:"remote_interpolation_delay_ms"` // クライアントが他プレイヤーを補間表示する遅延（ms、0〜1000）。
	RemoteCorrectionSpeed      float32 `json:"remote_correction_speed"`       // クライアントが予測位置をサーバー位置へ寄せる補正速度。
	MaxRewindMS                uint32  `json:"max_rewind_ms"`                 // ラグ補償で巻き戻せる最大時間（ms）。
	RewindWarningToleranceMS   uint32  `json:"rewind_warning_tolerance_ms"`   // クライアント申告と推定の巻き戻し量の差がこれを超えたら警告する（ms）。
}

// DefaultSettings は設定ファイル導入前の挙動を保つ値を返す。画像例の 49 ms を既定値にしない。
func DefaultSettings() Settings {
	return Settings{3, 100, 2.5, 250, 100}
}

// Validate は起動前に全項目を検査する。範囲外を丸めると編集ミスに気付けないためエラーにする。
func (settings Settings) Validate() error {
	if settings.SnapshotIntervalTicks < 1 {
		return fmt.Errorf("snapshot_interval_ticks must be 1..60")
	}
	if settings.SnapshotIntervalTicks > 60 {
		return fmt.Errorf("snapshot_interval_ticks must be 1..60 (at most one second between snapshots)")
	}
	if settings.RemoteInterpolationDelayMS > 1000 {
		return fmt.Errorf("remote_interpolation_delay_ms must be 0..1000")
	}
	if math.IsNaN(float64(settings.RemoteCorrectionSpeed)) {
		return fmt.Errorf("remote_correction_speed must be finite")
	}
	if math.IsInf(float64(settings.RemoteCorrectionSpeed), 0) {
		return fmt.Errorf("remote_correction_speed must be finite")
	}
	if settings.RemoteCorrectionSpeed < 0 {
		return fmt.Errorf("remote_correction_speed must be 0..10")
	}
	if settings.RemoteCorrectionSpeed > 10 {
		return fmt.Errorf("remote_correction_speed must be 0..10")
	}
	if settings.MaxRewindMS > 500 {
		return fmt.Errorf("max_rewind_ms must be 0..500 (same limit as C++)")
	}
	// 64 点の履歴は 63 Tick の時間幅。小数 Tick の補間用に両端を残す。
	if math.Ceil(float64(settings.MaxRewindMS)*60/1000)+1 > simulation.HistoryCapacity {
		return fmt.Errorf("max_rewind_ms exceeds history capacity")
	}
	if settings.RewindWarningToleranceMS > 1000 {
		return fmt.Errorf("rewind_warning_tolerance_ms must be 0..1000")
	}
	return nil
}

// networkSettings はクライアントが消費する 3 項目だけを既存形式へ変換する。巻き戻し 2 項目はサーバー専用。
func (settings Settings) networkSettings() protocol.NetworkSettings {
	return protocol.NetworkSettings{Revision: 1, SnapshotInterval: settings.SnapshotIntervalTicks,
		InterpolationDelayMS: settings.RemoteInterpolationDelayMS, CorrectionSpeed: settings.RemoteCorrectionSpeed}
}

// maximumRewindTicks は ms を 60 Hz の小数 Tick に直す。整数への切捨ては履歴参照時刻を変える。
func (settings Settings) maximumRewindTicks() float32 {
	return protocol.MillisecondsToTicks(float32(settings.MaxRewindMS))
}

// 空パスは CLI でファイルを指定しなかった場合だけ。指定ファイルの失敗は返す。
func LoadSettings(path string) (Settings, error) {
	settings := DefaultSettings()
	// ファイル指定自体がないときだけ既定動作で起動する。指定ファイルの読込み失敗とは区別する。
	if path == "" {
		return settings, nil
	}
	data, err := os.ReadFile(path)
	if err != nil {
		return Settings{}, fmt.Errorf("read config %q: %w", path, err)
	}
	return decodeSettings(data)
}

// decodeSettings は起動ファイルと管理要求で同じ型・範囲検証を共有する。
func decodeSettings(data []byte) (Settings, error) {
	fields, err := readJSONObject(data)
	if err != nil {
		return Settings{}, fmt.Errorf("config: %w", err)
	}
	settings := DefaultSettings()
	for key, value := range fields {
		switch key {
		case "snapshot_interval_ticks":
			err = json.Unmarshal(value, &settings.SnapshotIntervalTicks)
		case "remote_interpolation_delay_ms":
			err = json.Unmarshal(value, &settings.RemoteInterpolationDelayMS)
		case "remote_correction_speed":
			err = json.Unmarshal(value, &settings.RemoteCorrectionSpeed)
		case "max_rewind_ms":
			err = json.Unmarshal(value, &settings.MaxRewindMS)
		case "rewind_warning_tolerance_ms":
			err = json.Unmarshal(value, &settings.RewindWarningToleranceMS)
		default:
			return Settings{}, fmt.Errorf("unknown config key %q", key)
		}
		if err != nil {
			return Settings{}, fmt.Errorf("config %s: %w", key, err)
		}
	}
	if err = settings.Validate(); err != nil {
		return Settings{}, fmt.Errorf("config: %w", err)
	}
	return settings, nil
}

// Startup files and admin requests share strict duplicate/null/trailing-data checks.
func readJSONObject(data []byte) (map[string]json.RawMessage, error) {
	decoder := json.NewDecoder(bytes.NewReader(data))
	token, err := decoder.Token()
	if err != nil {
		return nil, err
	}
	if token != json.Delim('{') {
		return nil, fmt.Errorf("JSON object required")
	}
	fields := make(map[string]json.RawMessage)
	for decoder.More() {
		keyToken, err := decoder.Token()
		if err != nil {
			return nil, err
		}
		key, ok := keyToken.(string)
		if !ok {
			return nil, fmt.Errorf("invalid key")
		}
		if _, exists := fields[key]; exists {
			return nil, fmt.Errorf("duplicate key: %s", key)
		}
		var value json.RawMessage
		if err = decoder.Decode(&value); err != nil {
			return nil, err
		}
		if bytes.Equal(bytes.TrimSpace(value), []byte("null")) {
			return nil, fmt.Errorf("null is not allowed")
		}
		fields[key] = value
	}
	if _, err = decoder.Token(); err != nil {
		return nil, err
	}
	var extra any
	if err = decoder.Decode(&extra); err != io.EOF {
		return nil, fmt.Errorf("one JSON object required")
	}
	return fields, nil
}
