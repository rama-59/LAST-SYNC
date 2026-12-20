// 可視対象の定義受信完了の記録を担当するファイル。

package loadbot

import "time"

// observeDefinitionCompletion は全botの定義が揃うまでの時間を一度だけ記録する。
// AOIで対象が制限される場合は全員分を期待できないため記録しない。
func (client *bot) observeDefinitionCompletion(now time.Time) {
	if !client.result.AllDefinitionsAt.IsZero() {
		return
	}
	if client.result.JoinedAt.IsZero() {
		return
	}
	if client.config.Bots == 0 {
		return
	}
	count := 0
	for _, definition := range client.definitions {
		if definition.Scoped {
			// AOIは全員分を受け取らない。未達を0ms成功として記録しない。
			return
		}
		if definition.Active {
			count++
		}
	}
	if count == client.config.Bots {
		client.result.AllDefinitionsAt = now
		client.result.AllDefinitionsMS = float64(now.Sub(client.result.JoinedAt)) / float64(time.Millisecond)
	}
}
