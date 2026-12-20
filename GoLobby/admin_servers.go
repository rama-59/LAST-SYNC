// ワーカーと VM の状態を管理画面へ返す処理を担当するファイル。

package lobby

import "fmt"

// ServerStatus は管理画面に返すバトルサーバー（VM またはローカルプロセス）1台の状態。
type ServerStatus struct {
	VMID                  string `json:"vm_id"`       // VM ID（ローカルプロセスは local-N）。
	PowerState            string `json:"power_state"` // 電源状態（不明なら unknown）。
	MatchID               string `json:"match_id"`    // 担当中の試合ID。
	MatchPhase            string `json:"match_phase"` // 試合の段階（idle・waiting・preparing など）。
	Players               int    `json:"players"`     // 参加中のプレイヤー数。
	Capacity              int    `json:"capacity"`
	AdmissionOpen         bool   `json:"admission_open"`
	NetworkPolicyRevision uint64 `json:"network_policy_revision"`
	PublicPort            int    `json:"public_port"`      // クライアントが接続する公開ポート。
	LastError             string `json:"last_error"`       // 最後に起きたエラー。
	CooldownSeconds       int64  `json:"cooldown_seconds"` // 起動失敗後に割り当てを控える残り秒数。
}

// serverStatusesは保存済みの電源結果と予約情報だけを取得し、SSH/libvirtへ新規問い合わせしない。
func (p *VMPool) serverStatuses() []ServerStatus {
	p.mu.Lock()
	rows := make([]ServerStatus, len(p.nodes))
	providers := make([]Provider, len(p.nodes))
	for i, node := range p.nodes {
		phase := "idle"
		if node.busy {
			phase = "preparing"
		}
		if node.lease != nil {
			phase = "waiting"
		}
		seconds := int64(node.cooldown.Sub(p.now()).Seconds())
		if seconds < 0 {
			seconds = 0
		}
		rows[i] = ServerStatus{VMID: node.cfg.RoomID, PowerState: "unknown", MatchID: node.matchID, MatchPhase: phase, PublicPort: node.cfg.PublicPort, LastError: node.lastError, CooldownSeconds: seconds}
		providers[i] = node.provider
	}
	// poolのmutexを解放してから各電源管理のmutexを取得し、複数のロックを同時に保持しない。
	p.mu.Unlock()
	for i, provider := range providers {
		if vm, ok := provider.(*VMProvider); ok && vm.power != nil {
			vm.power.mu.Lock()
			rows[i].PowerState = vm.power.observedState
			if rows[i].LastError == "" {
				rows[i].LastError = vm.power.lastError
			}
			vm.power.mu.Unlock()
		}
	}
	return rows
}

// workerVMIDはpool利用権か、ローカルworkerの固定スロットを管理対象IDにする。
func workerVMID(worker Worker) string {
	if scoped, ok := worker.(interface{ VMID() string }); ok {
		return scoped.VMID()
	}
	if local, ok := worker.(*processWorker); ok {
		return fmt.Sprintf("local-%d", local.index+1)
	}
	return ""
}

// matchVMIDLockedはREADY前の予約も固定VMへ結び付ける。呼出元はLobby.muを所有する。
func (l *Lobby) matchVMIDLocked(m *match) string {
	if m == nil {
		return ""
	}
	if m.worker != nil {
		return workerVMID(m.worker)
	}
	if pool, ok := l.provider.(*VMPool); ok {
		pool.mu.Lock()
		defer pool.mu.Unlock()
		for _, node := range pool.nodes {
			if node.matchID == m.id {
				return node.cfg.RoomID
			}
		}
	}
	return ""
}

// monitorServersはVM一覧とロビーの試合状態を同じmatch_idで結合する。
func (l *Lobby) monitorServers() []ServerStatus {
	rows := []ServerStatus{}
	if pool, ok := l.provider.(*VMPool); ok {
		rows = pool.serverStatuses()
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	var queuedModes [6]bool
	for i := range l.tcpModes {
		queuedModes[i] = l.tcpModes[i].Len() != 0
	}
	if local, ok := l.provider.(*LocalProvider); ok {
		local.mu.Lock()
		for i, slot := range local.slots {
			state := "stopped"
			if slot.worker != nil && !slot.worker.isDead() {
				state = "running"
			}
			rows = append(rows, ServerStatus{VMID: fmt.Sprintf("local-%d", i+1), PowerState: state, MatchPhase: "idle", PublicPort: local.cfg.BasePort + i})
		}
		local.mu.Unlock()
	}
	for i := range rows {
		row := &rows[i]
		for id, m := range l.matches {
			if (row.MatchID != "" && row.MatchID == id) || (m.worker != nil && workerVMID(m.worker) == row.VMID) {
				row.MatchID = id
				row.Players = active(m)
				row.Capacity = m.capacity
				if m.worker != nil && m.networkPolicy != nil {
					row.NetworkPolicyRevision = m.networkPolicy.Revision
				}
				row.AdmissionOpen = m.isTCP && m.worker != nil && !m.started && !m.isAdmissionClosed && active(m) < m.capacity && !queuedModes[m.mode]
				row.MatchPhase = "waiting"
				if m.worker == nil {
					row.MatchPhase = "preparing"
				}
				if m.started {
					row.MatchPhase = "running"
				}
				break
			}
		}
	}
	return rows
}
