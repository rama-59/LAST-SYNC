// 管理サイトの AOI をロビーの試合準備行から読み取る。
package server

import (
	"bytes"
	"encoding/base64"
	"encoding/json"
	"errors"
	"io"
	"strings"
)

// DecodeInterestOptions は全8項目を要求し、欠落・重複・未知の項目と null を拒否する。
func DecodeInterestOptions(data []byte) (InterestOptions, error) {
	var opts InterestOptions
	fields := map[string]any{
		"nearEnter": &opts.NearEnter, "nearExit": &opts.NearExit,
		"farEnter": &opts.FarEnter, "farExit": &opts.FarExit,
		"coneEnterDeg": &opts.ConeEnterDegrees, "coneExitDeg": &opts.ConeExitDegrees,
		"lingerTicks": &opts.LingerTicks, "maxOthers": &opts.MaxOthers,
	}
	invalid := errors.New("invalid AOI settings document")
	reader := json.NewDecoder(bytes.NewReader(data))
	if token, err := reader.Token(); err != nil || token != json.Delim('{') {
		return opts, invalid
	}
	for reader.More() {
		name, err := reader.Token()
		key, ok := name.(string)
		if err != nil || !ok || fields[key] == nil {
			return opts, invalid
		}
		var raw json.RawMessage
		if reader.Decode(&raw) != nil || bytes.Equal(raw, []byte("null")) || json.Unmarshal(raw, fields[key]) != nil {
			return opts, invalid
		}
		delete(fields, key)
	}
	if token, err := reader.Token(); err != nil || token != json.Delim('}') || len(fields) != 0 || reader.Decode(new(any)) != io.EOF {
		return opts, invalid
	}
	return opts, opts.Validate()
}

// splitMatchInterest は任意の末尾 AOI をマップ ID と区別し、指定がなければ起動時設定を使えるようにする。
func splitMatchInterest(parts []string) ([]string, *InterestOptions, error) {
	value, present := strings.CutPrefix(parts[len(parts)-1], "aoi=")
	if !present {
		return parts, nil, nil
	}
	raw, err := base64.RawURLEncoding.DecodeString(value)
	if err != nil {
		return nil, nil, err
	}
	options, err := DecodeInterestOptions(raw)
	return parts[:len(parts)-1], &options, err
}
