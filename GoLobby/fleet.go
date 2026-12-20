package lobby

import (
	"errors"
	"regexp"
	"time"
)

// SlotID addresses one match worker. VM identifies the guest shared by several workers.
type FleetSlot struct {
	VM, Role, SlotID, MatchID string
	Port, Limit               int
	Busy                      bool
	Mode                      byte
	Started, Ended            time.Time
}

var fleetName = regexp.MustCompile(`^[a-z][a-z0-9_-]{0,31}$`)

func (cfg VMConfig) fleetID() string {
	if cfg.VMID != "" {
		return cfg.VMID
	}
	return cfg.RoomID
}

func validateFleetConfig(cfg VMConfig) error {
	if cfg.VMID == "" {
		if cfg.Role != "" || cfg.InitialLimit != nil {
			return errors.New("role and initial_limit require vm_id")
		}
		return nil
	}
	if !fleetName.MatchString(cfg.VMID) || (cfg.Role != "tdm" && cfg.Role != "br") || cfg.ManagePower || cfg.DomainUUID != "" || cfg.IdleShutdownSeconds != 0 {
		return errors.New("dedicated workers require a named always-on tdm or br guest")
	}
	if cfg.InitialLimit != nil && (*cfg.InitialLimit < 0 || *cfg.InitialLimit > 9) {
		return errors.New("invalid VM initial limit")
	}
	return nil
}

func validateFleetSlots(configs []VMConfig) error {
	rooms, ports, uuids := map[string]bool{}, map[int]bool{}, map[string]bool{}
	guests := map[string]string{}
	groups := map[string]VMConfig{}
	sizes := map[string]int{}
	for _, cfg := range configs {
		if err := validateFleetConfig(cfg); err != nil {
			return err
		}
		group := cfg.fleetID()
		if rooms[cfg.RoomID] || ports[cfg.PublicPort] || cfg.PublicPort < 55001 || cfg.PublicPort > 55009 || (cfg.DomainUUID != "" && uuids[cfg.DomainUUID]) {
			return errors.New("duplicate worker identity or invalid public UDP port")
		}
		if id, ok := guests[cfg.GuestHost]; ok && id != group {
			return errors.New("guest is assigned to multiple VMs")
		}
		if other, ok := groups[group]; ok {
			if cfg.VMID == "" || other.VMID != cfg.VMID || cfg.Role != other.Role || cfg.GuestHost != other.GuestHost || cfg.PublicHost != other.PublicHost ||
				cfg.GuestUser != other.GuestUser || cfg.IdentityFile != other.IdentityFile || cfg.KnownHostsFile != other.KnownHostsFile ||
				(cfg.InitialLimit == nil) != (other.InitialLimit == nil) || cfg.InitialLimit != nil && *cfg.InitialLimit != *other.InitialLimit {
				return errors.New("inconsistent settings for slots sharing a VM")
			}
		}
		rooms[cfg.RoomID], ports[cfg.PublicPort], uuids[cfg.DomainUUID] = true, true, true
		guests[cfg.GuestHost], groups[group] = group, cfg
		sizes[group]++
	}
	for group, cfg := range groups {
		if cfg.InitialLimit != nil && *cfg.InitialLimit > sizes[group] {
			return errors.New("initial_limit exceeds provisioned slots")
		}
	}
	return nil
}

func defaultFleetLimits(nodes []vmPoolNode) map[string]int {
	limits := make(map[string]int)
	for _, node := range nodes {
		limits[node.cfg.fleetID()]++
	}
	for _, node := range nodes {
		if node.cfg.InitialLimit != nil {
			limits[node.cfg.fleetID()] = *node.cfg.InitialLimit
		}
	}
	return limits
}

func roleForMode(mode byte) string {
	if mode == 5 {
		return "br"
	}
	return "tdm"
}

func (p *VMPool) nextSlotLocked(mode byte) (int, bool) {
	used := map[string]int{}
	for _, node := range p.nodes {
		if node.busy {
			used[node.cfg.fleetID()]++
		}
	}
	fallback := -1
	wait := false
	now := p.now()
	for i, node := range p.nodes {
		if node.cfg.Role != "" && node.cfg.Role != roleForMode(mode) {
			continue
		}
		if node.busy || used[node.cfg.fleetID()] >= p.limits[node.cfg.fleetID()] {
			wait = true
			continue
		}
		if now.Before(node.cooldown) {
			continue
		}
		if node.cfg.Role != "" {
			return i, true
		}
		if fallback < 0 {
			fallback = i
		}
	}
	return fallback, wait
}

// Account for reservations made before the asynchronous SSH launch reaches the pool.
func (l *Lobby) canReserveModeLocked(mode byte) bool {
	p, ok := l.provider.(*VMPool)
	if !ok || !p.dedicated {
		return true
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	used, idle := map[string]int{}, map[string]int{}
	claims := map[string]bool{}
	now := p.now()
	for _, node := range p.nodes {
		id := node.cfg.fleetID()
		if node.busy {
			used[id]++
			claims[node.matchID] = true
		} else if !now.Before(node.cooldown) {
			idle[id]++
		}
	}
	capacity := map[string]int{}
	for _, node := range p.nodes {
		id := node.cfg.fleetID()
		if n, ok := idle[id]; ok {
			capacity[node.cfg.Role] += max(0, min(n, p.limits[id]-used[id]))
			delete(idle, id)
		}
	}
	for id, m := range l.matches {
		if !claims[id] && m.worker == nil {
			capacity[roleForMode(m.mode)]--
		}
	}
	role := roleForMode(mode)
	if capacity[role] > 0 {
		return true
	}
	// Reserve any compatible legacy slots for role-specific overflows already in flight.
	return capacity[""]+min(0, capacity["tdm"])+min(0, capacity["br"]) > 0
}

func (p *VMPool) fleetSlotLocked(i int) FleetSlot {
	n := &p.nodes[i]
	id := n.cfg.fleetID()
	s := FleetSlot{VM: id, Role: n.cfg.Role, SlotID: n.cfg.RoomID, Port: n.cfg.PublicPort, Limit: p.limits[id], Busy: n.busy, MatchID: n.matchID}
	if n.busy {
		s.Started = n.started
		s.Mode = n.mode
	}
	return s
}

func (p *VMPool) FleetSlots() []FleetSlot {
	p.mu.Lock()
	defer p.mu.Unlock()
	slots := make([]FleetSlot, len(p.nodes))
	for i := range slots {
		slots[i] = p.fleetSlotLocked(i)
	}
	return slots
}

func (p *VMPool) finishHistoryLocked(i int) {
	s := p.fleetSlotLocked(i)
	s.Ended = p.now()
	if len(p.history) == 256 {
		copy(p.history, p.history[1:])
		p.history = p.history[:255]
	}
	p.history = append(p.history, s)
}

func (p *VMPool) FleetHistory() []FleetSlot {
	p.mu.Lock()
	defer p.mu.Unlock()
	return append([]FleetSlot(nil), p.history...)
}
