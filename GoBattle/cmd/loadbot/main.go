// 負荷試験用クライアントをコマンドラインから起動するファイル。

package main

import (
	"context"
	"encoding/json"
	"flag"
	"fmt"
	"os"
	"os/signal"
	"syscall"
	"time"

	"hkframework/battle/internal/loadbot"
	"hkframework/battle/protocol"
)

// run は負荷条件を読み取り、終了シグナルに連動してbotを停止した後、集計結果をJSONで出力する。
func run() error {
	config := loadbot.Config{}
	flag.BoolVar(&config.SnapshotDelta, "snapshot-delta", true, "decode entity delta snapshots and acknowledge pages")
	flag.StringVar(&config.EventMode, "combat-events", "quantized", "quantized only")
	flag.StringVar(&config.FireMode, "fire-mode", "random", "random (previous workload) or duty")
	flag.Float64Var(&config.FireRate, "fire-rate", 60.0/7, "requested shots/sec during duty on-period (weapon max=60/7)")
	flag.Float64Var(&config.FireDuty, "fire-duty", 0.35, "fraction of cycle spent firing, 0..1")
	flag.DurationVar(&config.FireCycle, "fire-cycle", 4*time.Second, "on/off cycle; per-bot phases are distributed")
	flag.StringVar(&config.Address, "server", fmt.Sprintf("127.0.0.1:%d", protocol.DefaultServerPort), "standalone GoBattle UDP address (not lobby-managed)")
	flag.IntVar(&config.Bots, "bots", 20, "independent UDP clients, 1..100")
	flag.DurationVar(&config.Duration, "duration", 35*time.Second, "total run duration including warmup")
	flag.DurationVar(&config.Warmup, "warmup", 5*time.Second, "exclude initial duration from traffic counts")
	flag.DurationVar(&config.Ramp, "ramp", 10*time.Millisecond, "delay between consecutive bot starts")
	flag.Int64Var(&config.Seed, "seed", 1, "repeatable movement/input random seed")
	output := flag.String("output", "", "JSON output path; default stdout")
	flag.Parse()
	if !config.SnapshotDelta {
		return fmt.Errorf("snapshot delta is mandatory in the current protocol")
	}
	if flag.NArg() != 0 {
		return fmt.Errorf("unexpected positional arguments")
	}
	ctx, cancel := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer cancel()
	result, err := loadbot.Run(ctx, config)
	if err != nil {
		return err
	}
	writer := os.Stdout
	if *output != "" {
		file, err := os.Create(*output)
		if err != nil {
			return err
		}
		defer file.Close()
		writer = file
	}
	return json.NewEncoder(writer).Encode(result)
}

// main は UDP 負荷試験ボットを実行する。失敗したらエラーを表示して終了コード1で終わる。
func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
