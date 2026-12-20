// ログの診断用コマンドを実行するファイル。

// logprobe は戦闘やボットを起動せず、初回の時刻付きログの遅延を切り分ける診断ツール。
package main

import (
	"encoding/json"
	"flag"
	"log"
	"os"
	"runtime"
	"time"
)

// main はログ出力1回にかかる時間（時刻整形の準備を含む）を計測して表示する。
func main() {
	prewarm := flag.Bool("prewarm-local", false, "resolve local timezone before the first timed Printf")
	flag.Parse()
	file, err := os.OpenFile(os.DevNull, os.O_WRONLY, 0600)
	if err != nil {
		log.Fatal(err)
	}
	defer file.Close()
	logger := log.New(file, "GoBattle ", log.LstdFlags)
	started := time.Now()
	if _, err = file.Write([]byte("raw write probe\n")); err != nil {
		log.Fatal(err)
	}
	rawMS := float64(time.Since(started)) / float64(time.Millisecond)
	preparationMS := float64(0)
	if *prewarm {
		started = time.Now()
		// 初回Printfが暗黙に行うLocalの解決だけを、計時区間の前に実行する。
		_, _ = time.Now().Zone()
		preparationMS = float64(time.Since(started)) / float64(time.Millisecond)
	}
	started = time.Now()
	logger.Printf("rewind warning probe=%d", 1)
	firstMS := float64(time.Since(started)) / float64(time.Millisecond)
	started = time.Now()
	logger.Printf("rewind warning probe=%d", 2)
	secondMS := float64(time.Since(started)) / float64(time.Millisecond)
	if err := json.NewEncoder(os.Stdout).Encode(struct {
		Go          string  `json:"go"`
		Prewarm     bool    `json:"prewarm_local"`
		Raw         float64 `json:"raw_write_ms"`
		Preparation float64 `json:"local_zone_preparation_ms"`
		First       float64 `json:"first_printf_ms"`
		Second      float64 `json:"second_printf_ms"`
	}{runtime.Version(), *prewarm, rawMS, preparationMS, firstMS, secondMS}); err != nil {
		log.Fatal(err)
	}
}
