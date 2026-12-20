// 試合開始前の空き枠への待機参加者の追加を担当するファイル。

package lobby

import "context"

// FillTCPMatchLockedはReady順に開始前の空き枠を予約する。呼び出し元がLobby.muを保持する。
func (_lobby *Lobby) FillTCPMatchLocked(_match *match) {
	if _match.started {
		// 開始後の参加は既存参加者の再接続だけに限定する。
		return
	}
	if _match.isAdmissionClosed {
		// 開始とADMITが競合した可能性があるため、同じ試合へ追加要求を繰り返さない。
		return
	}

	for active(_match) < _match.capacity {
		session := _lobby.popTCPModeLocked(_match.mode)
		if session == nil {
			return
		}

		participant := &participant{session: session, active: true}
		session.match = _match.id
		session.state = "preparing"
		_match.members[session.member] = participant

		if _match.worker == nil {
			// 準備完了後に初期参加者の次へ登録する。initialはfalseのまま維持する。
			_match.pendingAdmissions = append(_match.pendingAdmissions, participant)
			continue
		}
		if _lobby.admitLocked(_match, participant) == nil {
			// ADMITの確認後だけassignedになるため、未確認の参加権は通知されない。
			continue
		}

		// ACK消失ならワーカーに参加権が残り得る。取消確認まで枠を再利用しない。
		_match.isAdmissionClosed = true
		commandContext, cancelCommand := context.WithTimeout(_lobby.ctx, _lobby.cfg.CommandTimeout)
		operationError := _match.worker.Revoke(commandContext, session.member)
		cancelCommand()
		if operationError != nil {
			// 参加権の状態を確定できなければ既存のRESET経路で試合全体を解放する。
			_lobby.finishLocked(_match, "idle", "battle server admission cleanup failed")
			return
		}

		delete(_match.members, session.member)
		session.match = ""
		session.state = "idle"
		session.detail = "battle server admission closed; Ready again for the next match"
		return
	}
}
