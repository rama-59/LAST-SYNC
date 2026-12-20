package lobby

import (
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
)

func (p *VMPool) checkLimitLocked(vm string, limit int) error {
	slots := 0
	for _, node := range p.nodes {
		if node.cfg.VMID == vm && vm != "" {
			slots++
		}
	}
	if slots == 0 || limit < 0 || limit > slots {
		return errors.New("unknown dedicated VM or limit outside its provisioned slots")
	}
	return nil
}

// OpenFleetLimits overlays saved operator changes on the provisioned slot counts.
func (p *VMPool) OpenFleetLimits(path string) error {
	p.mu.Lock()
	defer p.mu.Unlock()
	if !p.dedicated {
		return nil
	}
	data, err := os.ReadFile(path)
	if err != nil && !errors.Is(err, os.ErrNotExist) {
		return err
	}
	if err == nil {
		var saved map[string]int
		if len(data) > 16384 || json.Unmarshal(data, &saved) != nil || saved == nil {
			return errors.New("invalid fleet limits file")
		}
		for vm, limit := range saved {
			if err := p.checkLimitLocked(vm, limit); err != nil {
				return err
			}
		}
		for vm, limit := range saved {
			p.limits[vm] = limit
		}
	}
	p.limitsPath = path
	return nil
}

func (p *VMPool) SetFleetLimit(vm string, limit int) error {
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.closed {
		return errors.New("VM pool closed")
	}
	if err := p.checkLimitLocked(vm, limit); err != nil {
		return err
	}
	if p.limitsPath != "" {
		saved := map[string]int{}
		for _, node := range p.nodes {
			if id := node.cfg.VMID; id != "" {
				saved[id] = p.limits[id]
			}
		}
		saved[vm] = limit
		if err := saveFleetLimits(p.limitsPath, saved); err != nil {
			return err
		}
	}
	p.limits[vm] = limit
	p.notifyLocked()
	return nil
}

func saveFleetLimits(path string, limits map[string]int) error {
	f, err := os.CreateTemp(filepath.Dir(path), ".fleet-limits-*")
	if err != nil {
		return err
	}
	defer os.Remove(f.Name())
	err = json.NewEncoder(f).Encode(limits)
	if err == nil {
		err = f.Sync()
	}
	if closeErr := f.Close(); err == nil {
		err = closeErr
	}
	if err != nil {
		return err
	}
	return os.Rename(f.Name(), path)
}
