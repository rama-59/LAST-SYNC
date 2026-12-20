// ロビーからの制御コマンドと試合状態の連携を担当するファイル。

package server

import (
	"fmt"
	"io"
	"math/rand/v2"
	"strconv"
	"strings"
	"time"

	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
)

// base64本文8192 byteに既存のコマンド名・32桁要求ID・区切り45 byteを加える。改行は含まない。
const LobbyControlMaxLine = 8192 + len("lobby-admin ") + 32 + 1

// 標準入力の受信だけを別 goroutine に任せ、状態の変更は Run に集約する。
func (server *Server) EnableLobby(commands <-chan string, output io.Writer) {
	server.managed = true
	server.control = commands
	server.controlOutput = output
}

// milliseconds は worker 起動からの単調な経過ミリ秒を返す。暦時刻や Unix 時刻ではない。
func (server *Server) milliseconds(now time.Time) uint64 {
	// 起点より前の試験時刻でも uint64 への変換で巨大な待ち時間を作らない。
	if now.Before(server.clockOrigin) {
		return 0
	}
	return uint64(now.Sub(server.clockOrigin) / time.Millisecond)
}

// emit は GoLobby が読む HKLOBBY 行を出す。入場券などの秘密値は fields に含めない。
func (server *Server) emit(operation string, fields ...any) {
	// 管理出力を持たない単独起動にはロビー用の通知を出さない。
	if server.controlOutput == nil {
		return
	}
	values := []any{"HKLOBBY", operation}
	values = append(values, fields...)
	_, err := fmt.Fprintln(server.controlOutput, values...)
	// 失敗を Run に持ち帰る。ロビーへ返答できないのに処理成功とみなさない。
	if err != nil {
		server.controlError = err
	}
}

// handleControl はロビー専用 stdin の命令を検証して適用する。false は要求の拒否で、試合ループは継続する。
func (server *Server) handleControl(line string) bool {
	if len(line) > LobbyControlMaxLine {
		return false // 行が長すぎる。
	}
	parts := strings.Fields(line)
	// 空行は管理要求ではない。先頭要素へアクセスする前に除外する。
	if len(parts) == 0 {
		return false
	}
	// 準備→チケット登録→入場、失効、終了後の再利用を管理する。UDP のゲーム入力とは別経路。
	switch parts[0] {
	case "lobby-admin":
		return server.handleAdminControl(parts)
	case "lobby-prepare":
		parts, reserved, err := splitMatchInterest(parts)
		if err != nil {
			return false
		}
		mode := matchMode(0)
		if text, hasMode := strings.CutPrefix(parts[len(parts)-1], "mode="); hasMode {
			if len(text) != 1 || text[0] < '1' || text[0] > '5' {
				return false
			}
			mode = matchMode(text[0] - '0')
			parts = parts[:len(parts)-1]
		}
		// lobby-prepare match-1 1 2 60000 30000 15000
		// 未使用 worker を待機試合へ移す。READY は準備完了であり、試合開始ではない。
		// 試合 ID・人数・三つの待ち時間が揃わない要求は、部分的な準備状態を作らず拒否する。
		if len(parts) != 7 && len(parts) != 8 {
			return false
		}
		values := make([]uint64, 5)
		for index := range values {
			value, err := strconv.ParseUint(parts[index+2], 10, 32)
			if err != nil {
				return false // 数値欄が数値でない（または32bitを超える）。
			}
			values[index] = value
		}
		// ロビーの定員が、この worker の起動時上限を越える割当ては受けない。
		if values[1] > uint64(server.maxPlayers) {
			return false
		}
		// 接続中の参加者がいる worker を別の試合へ付け替えない。
		if len(server.sessions) != 0 {
			return false
		}
		next := server.admission
		if !next.prepare(parts[1], int(values[0]), int(values[1]), values[2], values[3], values[4]) {
			return false // 試合準備の値が不正（admission.prepare が拒否）。
		}
		if mode != 0 {
			if len(parts) != 8 || int(values[1]) != mode.capacity() {
				return false
			}
			if !server.mapCatalog[parts[7]].supportsMode(mode) {
				return false
			}
			next.mode = mode
			if mode == battleRoyale {
				candidates := server.mapCatalog[parts[7]].ringCenters()
				if len(candidates) == 0 {
					return false
				}
				next.ringFinal = candidates[rand.IntN(len(candidates))]
			}
		}
		previousMap := server.activeMap
		if len(parts) == 8 && !server.selectMap(parts[7]) {
			return false // 指定されたマップIDに切り替えられない（未登録または切り替え不可の状態）。
		}
		if mode != 0 {
			server.preModeMap = previousMap
		}
		server.activeInterest = server.startupInterest
		if reserved != nil {
			server.activeInterest = *reserved
		}
		if mode == battleRoyale && (server.delivery.BattleRoyaleFullInterest || (reserved == nil && !server.hasStartupInterest)) {
			// BR専用の人数枠を選んでも、保存済みの距離・扇形・保持時間は引き継ぐ。
			server.activeInterest.MaxOthers = mode.capacity() - 1
		}
		server.interest = server.activeInterest.limits()
		server.admission = next
		server.emit("READY", parts[1])
	case "lobby-admit":
		// lobby-admit member-id <32桁の入場券> [0|1]
		// UDP 接続前に入場券を登録する。同じ券の再送は admission 側で重複として扱う。
		if len(parts) < 3 {
			return false // 参加者IDと入場券がそろっていない。
		}
		if len(parts) > 4 {
			return false // 引数が多すぎる。
		}
		// 省略時は初期招待人数から自動判定。明示値は 0/1 だけを受ける。
		initial := -1
		if len(parts) == 4 {
			if parts[3] == "0" {
				initial = 0
			} else if parts[3] == "1" {
				initial = 1
			} else {
				return false // 初期メンバー指定は 0 か 1 だけ。
			}
		}
		if !server.admission.admit(parts[1], parts[2], initial) {
			return false // 入場登録が拒否された（admission.admit の検査に失敗）。
		}
		server.emit("ADMIT", server.admission.matchID, parts[1])
	case "lobby-revoke":
		// lobby-revoke person-1
		// 券を失効させ、接続済みなら外す。未接続でも以後の Handshake で入場させない。
		if len(parts) != 2 {
			return false // 引数は参加者IDの1つだけ。
		}
		if !identifier(parts[1]) {
			return false // 参加者IDの形式が不正。
		}
		// 準備済みの試合がなければ失効させる割当てがない。成功通知も出さない。
		if !server.admission.active {
			return false
		}
		if m := server.admission.revoke(parts[1]); m != nil {
			// 通信断中に明示退出が確定した場合も、戻れない席を生存人数に残さない。
			server.forfeitRoyale(server.players[m.clientID])
			if peer := server.sessions[m.clientID]; peer != nil {
				// 既存のKICKED=5を使い、宛先とACK情報を消す前に通知する。
				if err := server.send(peer, protocol.Disconnect, []byte{5}); err != nil {
					server.controlError = err
				}
				server.remove(peer)
			}
		}
		server.emit("REVOKE", server.admission.matchID, parts[1])
	case "lobby-reset":
		// lobby-reset
		// 接続・保持プレイヤー・履歴・結果を消し、worker を次の割当てに使える状態へ戻す。
		// 準備前でも RESET 応答は返す。起動時設定やマップは読み直さない。
		if len(parts) != 1 {
			return false // lobby-reset は引数を取らない。
		}
		// 先に終了扱いにすることで remove の「再入場用に保持する」分岐を無効にする。
		server.admission.finished = true
		for _, peer := range server.sessions {
			// RESETは試合の停止。既存のSERVER_SHUTDOWN=2を使う（UDPの到達保証はない）。
			if err := server.send(peer, protocol.Disconnect, []byte{2}); err != nil {
				server.controlError = err
			}
			server.remove(peer)
		}
		server.players = make(map[uint32]*session)
		server.history = simulation.History{}
		server.replay = nil
		server.finishTraffic("match_reset", time.Now())
		if server.admission.mode != 0 {
			server.applyMap(server.preModeMap)
			server.preModeMap = activeMap{}
			server.activeInterest = server.startupInterest
			server.interest = server.activeInterest.limits()
		}
		server.admission = admission{}
		// 開始済み試合を消した場合は世代を進め、遅れて届く旧入力を次の試合で拒否できるようにする。
		if server.started {
			server.epoch++
		}
		server.started = false
		server.ended = false
		server.finalSent = false
		server.resultAt = time.Time{}
		server.emit("RESET")
	// 未知の管理命令は成功応答を出さない。似た名前から操作を推測しない。
	default:
		return false
	}
	return true
}

// updateLobby は待機・開始・中止を進め、最終状態の配送を待ってから結果をロビーへ返す。
func (server *Server) updateLobby(now time.Time) {
	if !server.managed {
		// 単独起動の開始は autoStart が担当する。ロビーの状態機械を動かさない。
		return
	}
	if !server.admission.active {
		// 割当てのない worker から START／CANCEL／RESULT を出さない。
		return
	}
	if server.admission.finished {
		// 結果・中止は通知済みなので二重送信せず、RESET を待つ。
		return
	}
	if !server.ended {
		// 試合終了までは入場待ちと全員離脱の猶予を進め、返された状態遷移を適用する。
		action := server.admission.update(server.milliseconds(now))
		if action == 2 {
			// 待機中の全員離脱、または試合中の空状態が猶予切れ。結果処理へ進まず中止を返す。
			server.finishReplay()
			server.emit("CANCEL", server.admission.matchID)
			return
		}
		if action == 1 {
			// 10 秒の開始予告が完了したので、試合時計と入力世代を初期化して開始を通知する。
			server.startMatch()
			server.emit("START", server.admission.matchID)
		}
	}
	if !server.admission.started {
		// 待機段階には確定戦績がない。RESULT の組立てへ進まない。
		return
	}
	if !server.ended {
		// 進行中の戦績を最終結果として返すとロビーに RESET されるため、終了を待つ。
		return
	}
	if server.resultAt.IsZero() {
		// 配送待ちの開始時刻を一度だけ保存する。毎 Tick 更新すると待ち期限が来なくなる。
		server.resultAt = now
	}
	// 結果通知で Provider が RESET するため、最終 Snapshot の ACK を先に待つ。
	if now.Sub(server.resultAt) < 5*time.Second {
		if !server.finalSent {
			// まだ最終状態を Reliable に積んでいない。先に RESULT を出すと配信前に RESET される。
			return
		}
		for _, peer := range server.sessions {
			if peer.quantized != nil {
				if peer.quantized.finalModeStatus != nil || len(peer.quantized.finalPayloads) != 0 {
					// ACKで空いた直後は、まだReliableへ登録していない最終ページが残り得る。
					// このtick後半で登録する前にRESULTを出し、ロビーからRESETされるのを防ぐ。
					return
				}
			}
			if peer.reliable.PendingCount() != 0 {
				// 重要通知に ACK 待ちが残る間は RESULT を遅らせる。ただし外側の 5 秒期限で打ち切る。
				return
			}
		}
	}
	fields := []any{server.admission.matchID}
	for _, m := range server.admission.members {
		if peer := server.players[m.clientID]; peer != nil {
			winner := 0
			if peer.state.Winner {
				winner = 1
			}
			fields = append(fields, fmt.Sprintf("%d:%d:%d:%d", m.clientID, peer.state.Kills, peer.state.Deaths, winner))
		}
	}
	server.finishReplay()
	server.emit("RESULT", fields...)
	server.admission.finished = true
}
