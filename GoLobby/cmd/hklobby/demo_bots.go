package main

import (
	"context"
	"log"
	"os/exec"
	"strconv"
	"time"

	lobby "hkframework/lobby"
)

// matchBotRunner は選択した試合IDだけに接続する対戦Botを一つの子プロセスで動かす。
func matchBotRunner(path, directory, lobbyURL, mapDirectory, battleHost string) lobby.MatchBotRunner {
	return func(ctx context.Context, spec lobby.Spec, count int) error {
		args := []string{"-lobby-url=" + lobbyURL, "-match-id=" + spec.MatchID,
			"-match-mode=" + strconv.Itoa(int(spec.Mode)), "-map-id=" + spec.MapID, "-bots=" + strconv.Itoa(count),
			"-play-match", "-name-prefix=Bot", "-duration=15m", "-preparation-timeout=30s", "-exit-on-stdin-close"}
		if mapDirectory != "" {
			args = append(args, "-map-directory="+mapDirectory)
		}
		if battleHost != "" {
			args = append(args, "-battle-host="+battleHost)
		}
		cmd := exec.CommandContext(ctx, path, args...)
		cmd.Dir = directory
		cmd.Stderr = log.Writer()
		// ロビー終了時は標準入力を閉じる。応答がない場合だけこの子プロセスを停止する。
		input, err := cmd.StdinPipe()
		if err != nil {
			return err
		}
		cmd.Cancel = input.Close
		cmd.WaitDelay = 3 * time.Second
		return cmd.Run()
	}
}
