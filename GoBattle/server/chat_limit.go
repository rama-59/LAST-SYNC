// チャット送信頻度の制限を担当するファイル。

package server

import "time"

// チャットは全員の再送キュー (最大 32 件) に積まれる。
// 1 人が連投すると他の参加者のキューが溢れて切断されるため、送信者ごとに回数を制限する。
const chatWindow = time.Second

// chatLimitPerWindow は一つの時間枠内で一人が送れるチャット件数の上限。
const chatLimitPerWindow = 3

// allowChat はこの送信者がいまチャットを送ってよいかを返す。
// 許可した場合だけ回数を数える。拒否された投稿は配信せず、静かに捨てる。
func (peer *session) allowChat(now time.Time) bool {
	// 窓の外 (最初の投稿、または 1 秒以上空いた投稿) なら数え直す
	windowExpired := now.Sub(peer.chatWindowStart) >= chatWindow
	if windowExpired {
		peer.chatWindowStart = now
		peer.chatCount = 0
	}

	// 窓の中で上限に達していたら拒否する
	if peer.chatCount >= chatLimitPerWindow {
		return false
	}

	peer.chatCount++
	return true
}
