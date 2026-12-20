// 受信した入力の蓄積とシミュレーションへの適用を担当するファイル。

package server

import "hkframework/battle/protocol"

// pendingInput は次の固定更新までに届いた入力をまとめたもの。
type pendingInput struct {
	latest     protocol.Command // 最後に届いた入力。
	hasCommand bool             // 未適用の入力が届いているなら true。
	pressed    byte             // 期間中に一度でも押された短押しボタン（ジャンプ・射撃・リロード）のビット和。
}

// accumulate は次の固定更新までの複数入力を一つにまとめる。移動・視点は最後の値を採用する。
func (input *pendingInput) accumulate(command protocol.Command) {
	input.latest = command
	input.hasCommand = true
	// ジャンプ・射撃・リロードの短い押下だけをまとめ、ADS は最新値を使う。
	input.pressed |= command.Buttons & protocol.ButtonEdges
}

// take は一度だけ入力を取り出してキューを空にする。短い押下を次 Tick へ持ち越さない。
func (input *pendingInput) take() protocol.Command {
	command := input.latest
	command.Buttons = command.Buttons&protocol.ButtonHeld | input.pressed
	*input = pendingInput{}
	return command
}

// command は今回適用する入力を返し、新規入力の処理済み番号を Snapshot 用に更新する。
func (peer *session) command(tick uint32) protocol.Command {
	if peer.pending.hasCommand {
		command := peer.pending.take()
		peer.lastApplied = command
		peer.lastAppliedTick = tick
		peer.hasApplied = true
		// 実際に適用した入力番号だけをスナップショットに反映する。
		peer.state.LastProcessedSequence = command.Sequence
		return command
	}
	command := peer.lastApplied
	command.ClientID = peer.id
	// 新規受信でない補完入力に番号や押下を付けると、未受信入力の ACK や射撃の重複になる。
	command.Sequence = 0
	command.Tick = tick
	command.Buttons = 0
	hold := false
	if peer.hasApplied {
		// 短い UDP 欠落では最大 6 Tick だけ移動を維持する。実時間では 60 Hz で約 100 ms。
		if tick-peer.lastAppliedTick <= 6 {
			hold = true
		}
	}
	// 欠落が長引いたら移動を止める。重力は Motion.Apply で引き続き更新される。
	if hold {
		command.Buttons = peer.lastApplied.Buttons & protocol.ButtonHeld
	} else {
		command.Move = [3]float32{}
	}
	return command
}
