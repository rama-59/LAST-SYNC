// ロビーからの制御入力における長い行と復帰を検証するファイル。

package main

import (
	"context"
	"strings"
	"testing"
)

// 長い正常行と過長行の後にも制御入力を処理し、試合を終了させない。
func TestLobbyInputLongLineAndRecovery(t *testing.T) {
	valid := "lobby-admin " + strings.Repeat("a", 32) + " " + strings.Repeat("A", 8192)
	for _, ending := range []string{"\n", "\r\n", ""} {
		commands := make(chan string, 4)
		readLobbyCommands(context.Background(), strings.NewReader(valid+"\n"+strings.Repeat("x", 100000)+"\n"+"lobby-reset"+ending), commands)
		close(commands)
		var got []string
		for line := range commands {
			got = append(got, line)
		}
		if len(got) != 2 {
			t.Fatalf("ending %q: got %d commands; long input stopped or escaped reader", ending, len(got))
		}
		if got[0] != valid {
			t.Fatal("valid command changed")
		}
		if got[1] != "lobby-reset" {
			t.Fatal("valid command changed")
		}
	}
}
