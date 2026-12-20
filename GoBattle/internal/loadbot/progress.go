package loadbot

import "time"

// Progress は表示用の値だけを保持し、接続や入場チケットは外へ渡さない。
type Progress struct {
	Result   BotResult
	HP       uint16
	Started  bool
	Finished bool
	Done     bool
}

func (client *bot) publishProgress(done bool) {
	result := client.result
	if !done {
		if !client.lastSnapshot.IsZero() {
			result.LastSnapshotAgeMS = time.Since(client.lastSnapshot).Milliseconds()
		}
	}
	client.config.OnProgress(Progress{
		Result: result,
		HP:     client.play.own.HP, Started: client.play.started,
		Finished: client.play.finished, Done: done,
	})
}
