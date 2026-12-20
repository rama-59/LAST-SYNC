package lobby

import (
	"context"
	"encoding/json"
	"errors"
)

// Called outside Lobby.mu, after PREPARE/READY and before assigning m.worker.
// New and reused workers must confirm the same reservation's frozen settings.
func applyReservedNetworkPolicy(ctx context.Context, w Worker, matchID string, policy *networkPolicyState) error {
	if policy == nil || policy.Settings == nil {
		return nil
	}
	request := func(method, path string, body []byte) (int, []byte, error) {
		if scoped, ok := w.(interface {
			AdminForMatch(context.Context, string, string, string, []byte) (int, []byte, error)
		}); ok {
			return scoped.AdminForMatch(ctx, matchID, method, path, body)
		}
		return 0, nil, errors.New("worker does not support match-scoped settings administration")
	}
	code, data, err := request("GET", "/v1/state", nil)
	var state struct {
		Instance string `json:"instance_id"`
		Revision uint64 `json:"revision"`
	}
	if err != nil || code != 200 || len(data) > 256*1024 || json.Unmarshal(data, &state) != nil || !hexToken(state.Instance, 32) || state.Revision == 0 || state.Revision > 1<<53-1 {
		return errors.New("cannot verify worker settings generation")
	}
	id, err := secret(16)
	if err != nil {
		return err
	}
	body, _ := json.Marshal(networkPolicyRequest{ID: id, Instance: state.Instance, Revision: state.Revision, Settings: policy.Settings})
	code, data, err = request("POST", "/v1/settings", body)
	var result struct {
		ID     string `json:"request_id"`
		Status string `json:"status"`
		State  struct {
			Instance string          `json:"instance_id"`
			Revision uint64          `json:"revision"`
			Settings networkSettings `json:"settings"`
		} `json:"state"`
	}
	if err != nil || code != 200 || len(data) > 256*1024 || json.Unmarshal(data, &result) != nil || result.ID != id || (result.Status != "applied" && result.Status != "unchanged") || result.State.Instance != state.Instance || result.State.Settings != *policy.Settings || result.Status == "unchanged" && result.State.Revision != state.Revision || result.Status == "applied" && result.State.Revision != state.Revision+1 {
		return errors.New("worker did not confirm reserved network settings")
	}
	return nil
}
