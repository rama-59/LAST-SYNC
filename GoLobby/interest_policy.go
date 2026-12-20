// 次試合に使う AOI の検証と、既存通信設定を保持した部分更新を担当する。
package lobby

import (
	"bytes"
	"encoding/json"
	"errors"
	"math"
	"reflect"
)

// interestOptions は GoBattle と同じ単位・制約で保存する AOI の選択条件。
type interestOptions struct {
	NearEnter        float64 `json:"nearEnter"`
	NearExit         float64 `json:"nearExit"`
	FarEnter         float64 `json:"farEnter"`
	FarExit          float64 `json:"farExit"`
	ConeEnterDegrees float64 `json:"coneEnterDeg"`
	ConeExitDegrees  float64 `json:"coneExitDeg"`
	LingerTicks      int64   `json:"lingerTicks"`
	MaxOthers        int     `json:"maxOthers"`
}

// valid は GoBattle の InterestOptions.Validate と同じ制約を適用する。
func (o interestOptions) valid() bool {
	unlimited := o.FarEnter == -1 && o.FarExit == -1
	radii := []float64{o.NearEnter, o.NearExit}
	if !unlimited {
		radii = append(radii, o.FarEnter, o.FarExit)
	}
	for _, value := range radii {
		if value < 0 || math.IsNaN(value) || math.IsInf(value, 0) {
			return false
		}
	}
	coneValid := o.ConeEnterDegrees == 0 && o.ConeExitDegrees == 0 ||
		0 < o.ConeEnterDegrees && o.ConeEnterDegrees <= o.ConeExitDegrees && o.ConeExitDegrees <= 360
	return o.NearEnter <= o.NearExit && o.FarEnter <= o.FarExit &&
		(unlimited || (o.NearEnter <= o.FarEnter && o.NearExit <= o.FarExit)) && coneValid &&
		o.LingerTicks >= 0 && o.LingerTicks <= math.MaxUint32 && o.MaxOthers >= 1 && o.MaxOthers <= 32
}

// UnmarshalJSON は欠落、null、重複、未知のキーを有効なゼロ値として扱わない。
func (o *interestOptions) UnmarshalJSON(data []byte) error {
	var fields map[string]json.RawMessage
	if networkJSON(data, &fields) != nil || len(fields) != 8 {
		return errors.New("all eight AOI settings required")
	}
	for _, key := range []string{"nearEnter", "nearExit", "farEnter", "farExit", "coneEnterDeg", "coneExitDeg", "lingerTicks", "maxOthers"} {
		value, present := fields[key]
		if !present || bytes.Equal(bytes.TrimSpace(value), []byte("null")) {
			return errors.New("all eight numeric AOI settings required")
		}
	}
	type values interestOptions
	var next values
	if networkJSON(data, &next) != nil || !interestOptions(next).valid() {
		return errors.New("AOI settings out of range")
	}
	*o = interestOptions(next)
	return nil
}

// valid は少なくとも一群の有効な設定があることを確認する。
func (r networkPolicyRequest) valid() bool {
	return (r.Settings != nil || r.AOI != nil) &&
		(r.Settings == nil || r.Settings.valid()) && (r.AOI == nil || r.AOI.valid())
}

// UnmarshalJSON は省略された設定群を保持し、明示された null を拒否する。
func (r *networkPolicyRequest) UnmarshalJSON(data []byte) error {
	type values networkPolicyRequest
	var next values
	var fields map[string]json.RawMessage
	if networkJSON(data, &next) != nil || json.Unmarshal(data, &fields) != nil || !networkPolicyRequest(next).valid() {
		return errors.New("valid settings or AOI required")
	}
	for _, key := range []string{"settings", "aoi"} {
		if value, present := fields[key]; present && bytes.Equal(bytes.TrimSpace(value), []byte("null")) {
			return errors.New("null settings group")
		}
	}
	*r = networkPolicyRequest(next)
	return nil
}

// copy は保存済み要求と呼び出し元の可変値を共有しない。
func (r networkPolicyRequest) copy() networkPolicyRequest {
	if r.Settings != nil {
		settings := *r.Settings
		r.Settings = &settings
	}
	if r.AOI != nil {
		aoi := *r.AOI
		r.AOI = &aoi
	}
	return r
}

// copy は予約した試合へ独立した設定の写しを渡す。
func (s networkPolicyState) copy() networkPolicyState {
	values := (networkPolicyRequest{Settings: s.Settings, AOI: s.AOI}).copy()
	s.Settings, s.AOI = values.Settings, values.AOI
	return s
}

// updated は指定された設定群だけを更新し、値が変わる場合に版を進める。
func (s networkPolicyState) updated(r networkPolicyRequest) (networkPolicyState, string) {
	next := s.copy()
	if r.Settings != nil {
		settings := *r.Settings
		next.Settings = &settings
	}
	if r.AOI != nil {
		aoi := *r.AOI
		next.AOI = &aoi
	}
	next.Configured = true
	status := "unchanged"
	if !reflect.DeepEqual(s.Settings, next.Settings) || !reflect.DeepEqual(s.AOI, next.AOI) {
		next.Revision++
		status = "saved"
	}
	return next, status
}
