package server

import (
	"strconv"
	"testing"

	"hkframework/battle/protocol"
)

// BenchmarkSteadyInterest は初回の定義を確認した後、観測者1人分の選択と通知準備を計測する。
func BenchmarkSteadyInterest(b *testing.B) {
	for _, players := range []int{2, 100} {
		b.Run(strconv.Itoa(players), func(b *testing.B) {
			battle, ids := interestFixture(players)
			peer := battle.sessions[ids[0]]
			grid := battle.buildInterestGrid(ids)
			now := metricNow()
			battle.selectGridInterest(peer, grid)
			if err := battle.queueDefinitions(peer, now); err != nil {
				b.Fatal(err)
			}
			for peer.reliable.PendingCount() > 0 {
				bundle, err := peer.reliable.Bundle()
				if err != nil {
					b.Fatal(err)
				}
				entries, err := protocol.DecodeReliable(bundle)
				if err != nil || len(entries) == 0 {
					b.Fatalf("初回定義の取得失敗: %v", err)
				}
				for _, entry := range entries {
					peer.reliable.OnAck(entry.Sequence)
				}
			}
			b.ReportAllocs()
			b.ResetTimer()
			for i := 0; i < b.N; i++ {
				battle.selectGridInterest(peer, grid)
				if err := battle.queueDefinitions(peer, now); err != nil {
					b.Fatal(err)
				}
			}
		})
	}
}
