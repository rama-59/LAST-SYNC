// 期限やキャンセルに対応したワーカー操作用の排他制御を担当するファイル。

package lobby

import (
	"context"
	"sync"
)

// contextMutexはworkerのPREPARE/RESETと管理読書きを直列化し、期限切れ要求を待機列から外す。
type contextMutex struct {
	once  sync.Once     // token の初期化を一度だけ行うためのもの。
	token chan struct{} // 容量1のチャネル。値が入っている間がロック保持中。
}

// LockContextは期限内に所有権を取得できた場合だけtrueを返す。
func (m *contextMutex) LockContext(ctx context.Context) bool {
	// 複数の呼び出しから同じロックを使えるよう、チャネルは一度だけ作る。
	m.once.Do(func() { m.token = make(chan struct{}, 1) })
	select {
	case m.token <- struct{}{}:
		// 取得とキャンセルが同時に起きた場合は、取得した枠を返して終了する。
		if ctx.Err() != nil {
			m.Unlock()
			return false // 取得と同時に期限切れになったので、取った枠を返して失敗にする。
		}
		return true
	case <-ctx.Done():
		return false // ロックを取れないまま期限切れ・取り消しになった。
	}
}

// Lockは既存のライフサイクル操作向けに期限なしで所有権を取得する。
func (m *contextMutex) Lock() { m.LockContext(context.Background()) }

// Unlockは取得済みの所有権を解放する。
func (m *contextMutex) Unlock() { <-m.token }
