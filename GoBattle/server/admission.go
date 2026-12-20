// 試合の参加権、参加者と開始待機状態の管理を担当するファイル。

package server

import (
	"strings"

	"hkframework/battle/simulation"
)

// C++ LobbyMatch の待機・入場規則。時刻は単調増加するミリ秒。
// 入場券は admission.members のキーとして保持する。券を含む map をログへ出さない。
type member struct {
	id        string // ロビー上のプレイヤーID（入場券は members のキー側に持つ）。
	clientID  uint32 // 入場後にサーバーが割り当てたクライアントID（未入場なら 0）。
	initial   bool   // 試合作成時に招待された初期メンバーなら true。
	joined    bool   // 一度でも入場したなら true。
	connected bool   // 現在接続中なら true。
	revoked   bool   // ロビーから入場を取り消されたなら true。
}

// admission はロビー管理時の試合1つ分の入場許可と開始待機の状態。時刻はすべてワーカー起動からの ms。
type admission struct {
	probes          map[string]*admissionProbe // UDPの計測中だけ保持し、試合のリセット時に破棄する。
	mode            matchMode
	ringFinal       simulation.Vec3    // 準備時に確定した最終リングの床面中心。
	active          bool               // ロビーから試合が割り当てられているなら true。
	started         bool               // 試合が開始したなら true。
	finished        bool               // 試合が終了・中止したなら true。
	extended        bool               // 開始前に初期人数より減ったため、待機時間を延長したなら true。
	matchID         string             // ロビーが付けた試合ID。
	members         map[string]*member // 入場券→参加者。
	initialExpected int                // 招待された初期メンバーの人数。
	initialCount    int                // 確定した初期メンバーの到着人数。これより減ったら待機を延長する。
	capacity        int                // 満員と見なす人数。揃ったら待機を打ち切って開始予告へ進む。
	initialResolved bool               // initialCount を確定したなら true。
	hasFirst        bool               // 最初の入場があったなら true。
	emptyGrace      bool               // 試合中に全員が離脱し、再接続猶予を計っているなら true。
	countdown       bool               // 開始予告（10秒カウントダウン）中なら true。
	countdownAt     uint64             // 開始予告を始めた時刻。
	emptyAt         uint64             // 試合中に全員が離脱した時刻。
	first           uint64             // 最初の入場時刻（待機時間の起点）。
	wait            uint64             // 最初の入場から開始予告までの待機時間。
	extension       uint64             // 人数が減ったときに待機時間へ加える延長分。
	load            uint64             // 初期メンバーの到着を待つ読み込み猶予。過ぎたらその時点の到着数で確定する。
}

// identifier は管理行の ID を区切り文字を含まない短い ASCII に制限する。入場の認証自体ではない。
func identifier(value string) bool {
	if len(value) == 0 {
		return false // 空のIDは使えない。
	}
	if len(value) > 64 {
		return false // IDが長すぎる（64文字超）。
	}
	for _, c := range []byte(value) {
		if c >= 'a' {
			if c <= 'z' {
				continue
			}
		}
		if c >= 'A' {
			if c <= 'Z' {
				continue
			}
		}
		if c >= '0' {
			if c <= '9' {
				continue
			}
		}
		if c == '-' {
			continue
		}
		return false // 許可していない文字（区切り文字など）が含まれている。
	}
	return true
}

// ticket は 16 byte の券を表す小文字 16 進数を検査する。秘密値をエラー文へ出さない。
func ticket(value string) bool {
	if len(value) != 32 {
		return false // 入場券は32桁の16進でなければならない。
	}
	// 通信形式で未設定を表す全ゼロを、有効な入場券として登録しない。
	if value == strings.Repeat("0", 32) {
		return false // 全ゼロは「未設定」を表すため入場券として使えない。
	}
	for _, c := range []byte(value) {
		if c >= '0' {
			if c <= '9' {
				continue
			}
		}
		if c >= 'a' {
			if c <= 'f' {
				continue
			}
		}
		return false // 小文字16進以外の文字が含まれている。
	}
	return true
}

// prepare は割当てが空のときだけ待機状態を作る。時刻と待ち時間の単位は全て ms。
func (match *admission) prepare(id string, initial, capacity int, wait, extension, load uint64) bool {
	// 進行中・待機中の割当てを上書きしない。再利用には先に RESET が必要。
	if match.active {
		return false // すでに試合が割り当て済み。
	}
	if !identifier(id) {
		return false // 試合IDの形式が不正。
	}
	if initial < 1 {
		return false // 初期人数が1人未満。
	}
	if initial > capacity {
		return false // 初期人数が定員を超えている。
	}
	if capacity < 1 || capacity > MaxConnectedPlayers {
		return false // 定員が範囲外（1〜MaxConnectedPlayers）。
	}
	if wait == 0 {
		return false // 待機時間 0 では開始判定ができない。
	}
	if wait > 86400000 {
		return false // 待機時間が1日を超えている。
	}
	if extension > 86400000 {
		return false // 延長時間が1日を超えている。
	}
	// 初期招待の読込み猶予が基本待機時間を越える、矛盾した時刻設定を拒否する。
	if load > wait {
		return false // 読み込み猶予が待機時間より長いのは矛盾。
	}
	*match = admission{active: true, matchID: id, members: make(map[string]*member), initialExpected: initial, capacity: capacity, wait: wait, extension: extension, load: load}
	return true
}

// admit はロビーから渡された券と参加者を対応付ける。ここでは UDP 接続済みにはしない。
func (match *admission) admit(id, token string, initialFlag int) bool {
	if !match.active {
		return false // 試合が割り当てられていない。
	}
	if match.finished {
		return false // 試合がすでに終わっている。
	}
	if !identifier(id) {
		return false // 参加者IDの形式が不正。
	}
	if !ticket(token) {
		return false // 入場券の形式が不正。
	}
	if initialFlag < -1 {
		return false // 入場券の形式が不正。
	}
	if initialFlag > 1 {
		return false // 初期メンバー指定が範囲外（-1・0・1 以外）。
	}
	if existing := match.members[token]; existing != nil {
		// 同じ券を別の参加者へ付け替える要求は、重複送信とみなさず拒否する。
		if existing.id != id {
			return false
		}
		// 失効済み券を再送で有効化しない。新しい割当てが必要。
		if existing.revoked {
			return false
		}
		// 開始後の再登録は、一度入場した本人の再接続だけを許す。
		if match.started {
			return existing.joined
		}
		return true
	}
	// 開始後に新規参加者を追加しない。既存券の再入場は上で判定済み。
	if match.started {
		return false
	}
	// 未接続・失効済みも記録を残すので、登録要求によるメモリ増大をここで制限する。
	if len(match.members) >= 1024 {
		return false
	}
	for _, existing := range match.members {
		if existing.id == id {
			return false // 同じ参加者IDがすでに別の入場券で登録されている。
		}
	}
	initial := len(match.members) < match.initialExpected
	if initialFlag != -1 {
		initial = initialFlag == 1
	}
	match.members[token] = &member{id: id, initial: initial}
	return true
}

// connectedCount は登録済み券の数でなく、現在接続している参加者数を数える。
func (match *admission) connectedCount() int {
	count := 0
	for _, m := range match.members {
		if m.connected {
			count++
		}
	}
	return count
}

// authorize は Handshake 時点の有効な券・参加資格・空きを検査し、許可した member を返す。
func (match *admission) authorize(token string) *member {
	if !match.active {
		return nil
	}
	// 終了後の worker へ遅れて到着した券を使わせない。
	if match.finished {
		return nil
	}
	m := match.members[token]
	if m == nil {
		return nil
	}
	if m.revoked {
		return nil
	}
	if match.started {
		// 招待されただけで試合開始に間に合わなかった参加者は、途中参加として拒否する。
		if !m.joined {
			return nil
		}
	}
	// 同じ接続の再送で席を二重消費しない。新しく接続する場合だけ定員を調べる。
	if !m.connected {
		if match.connectedCount() >= match.capacity {
			return nil
		}
	}
	return m
}

// resolveInitial は初期招待組の到着数を確定し、途中離脱で待機延長が必要か判断する基準を作る。
func (match *admission) resolveInitial(now uint64) {
	seen := 0
	for _, m := range match.members {
		if m.initial {
			if m.joined {
				seen++
			}
		}
	}
	if !match.initialResolved {
		resolved := seen == match.initialExpected
		// 招待組の全員が来なくても、読込み猶予を過ぎた時点の到着数で基準を確定する。
		if now-match.first >= match.load {
			resolved = true
		}
		if resolved {
			match.initialResolved = true
			match.initialCount = seen
		}
	}
	if match.initialResolved {
		if seen > match.initialCount {
			match.initialCount = seen
		}
	}
}

// joined は初回到着を待機時計の起点にし、再接続時も同じ member の履歴を引き継ぐ。
func (match *admission) joined(m *member, id uint32, now uint64) {
	if !match.hasFirst {
		match.hasFirst = true
		match.first = now
	}
	m.clientID = id
	m.joined = true
	m.connected = true
	match.resolveInitial(now)
}

// left は現在の接続だけを外す。joined を残すことで試合開始後も元参加者の再入場を許せる。
func (match *admission) left(m *member) {
	m.connected = false
	if !match.started {
		if match.initialResolved {
			if match.connectedCount() < match.initialCount {
				match.extended = true
			}
		}
	}
}

// findClient はサーバーが確定した ClientID からロビーの member を引く。
func (match *admission) findClient(id uint32) *member {
	// 未接続 member の初期値と一致させて、誤った人を退出・失効させない。
	if id == 0 {
		return nil
	}
	for _, m := range match.members {
		if m.clientID == id {
			return m
		}
	}
	return nil
}

// revoke は記録を削除せず失効印を残す。同じ券の再登録で入場を復活させないため。
func (match *admission) revoke(id string) *member {
	for _, m := range match.members {
		if m.id == id {
			m.revoked = true
			return m
		}
	}
	return nil
}

// countdownRemaining は開始予告の残り ms を Snapshot に渡す。開始の決定は update が行う。
func (match *admission) countdownRemaining(now uint64) uint32 {
	if !match.countdown {
		return 0
	}
	if match.started {
		return 0
	}
	if match.finished {
		return 0
	}
	if now <= match.countdownAt {
		return 10000
	}
	elapsed := now - match.countdownAt
	// update が開始へ遷移するまでは 1 ms を返す。0 の「予告なし」と区別する。
	if elapsed >= 10000 {
		return 1
	}
	return 10000 - uint32(elapsed)
}

// 0: 継続、1: 開始、2: 中止。遅い更新でも開始予告を丸ごと 10 秒確保する。
func (match *admission) update(now uint64) byte {
	if !match.active {
		return 0
	}
	if match.finished {
		return 0
	}
	// 誰も入場していない間は待機時計を始めない。worker 準備時間を参加者の待ち時間に含めない。
	if !match.hasFirst {
		return 0
	}
	count := match.connectedCount()
	// 開始後は満員や招待数を再判定せず、全員離脱から 60 秒の再接続猶予だけを管理する。
	if match.started {
		if count != 0 {
			match.emptyAt = 0
			match.emptyGrace = false
		} else if !match.emptyGrace {
			match.emptyAt = now
			match.emptyGrace = true
		} else if now-match.emptyAt >= 60000 {
			// 全員離脱が猶予を越えた。再接続待ちを終え、中止を一度だけ通知する状態にする。
			match.finished = true
			return 2
		}
		return 0
	}
	// 最初の入場後、開始前に全員が去った試合は中止する。試合中の猶予とは別規則。
	if count == 0 {
		match.finished = true
		return 2
	}
	// 予告開始から丸 10 秒を確保する。待機期限を過ぎた分で予告時間を短縮しない。
	if match.mode != 0 && count < match.capacity {
		match.countdown = false
		if now-match.first >= match.wait+match.extension {
			match.finished = true
			return 2
		}
		return 0
	}
	if match.countdown {
		if now-match.countdownAt >= 10000 {
			match.started = true
			return 1
		}
		return 0
	}
	match.resolveInitial(now)
	if match.initialResolved {
		if count < match.initialCount {
			match.extended = true
		}
	}
	deadline := match.wait
	// 初期到着人数より減った試合には、一度選んだ延長猶予を加える。
	if match.extended {
		deadline += match.extension
	}
	begin := count >= match.capacity
	if now-match.first >= deadline {
		begin = true
	}
	if begin {
		match.countdown = true
		match.countdownAt = now
	}
	return 0
}
