// lobbybot joins managed GoBattle workers through the normal TCP/TLS lobby.
package main

import (
	"context"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"os/signal"
	"syscall"
	"time"

	"hkframework/battle/internal/loadbot"
	"hkframework/battle/internal/lobbybot"
)

// run はコマンドライン引数を読み、ロビー経由の負荷試験を実行して結果を JSON で出力する。
func run() error {
	cfg := lobbybot.Config{}
	flag.StringVar(&cfg.LobbyURL, "lobby-url", "", "required: tls://host:port; tcp://literal-loopback:port for local tests only")
	flag.StringVar(&cfg.LobbyConnectAddress, "lobby-connect-address", "", "optional actual TLS host:port; certificate identity remains lobby-url host")
	flag.StringVar(&cfg.BattleHost, "battle-host", "", "optional explicit worker host override; preserves assigned port and credential")
	flag.IntVar(&cfg.MatchMode, "match-mode", 0, "queue for 1..4 players per team, 5 for solo BR100, or 0 for legacy Ready")
	flag.StringVar(&cfg.MatchID, "match-id", "", "join only this waiting match; with -play-match, -match-mode selects navigation maps only")
	flag.StringVar(&cfg.MapID, "map-id", "", "load the reserved map from server-catalog.json for a scoped match")
	exitOnStdinClose := flag.Bool("exit-on-stdin-close", false, "stop when the owning lobby closes stdin")
	flag.BoolVar(&cfg.PlayMatch, "play-match", false, "navigate the map, engage opponents and move into the battle royale ring")
	flag.StringVar(&cfg.MapDirectory, "map-directory", "", "match bot navigation maps directory (default Data/Maps)")
	flag.IntVar(&cfg.Bots, "bots", 2, fmt.Sprintf("independent managed clients, 1..%d (not a capacity/performance guarantee)", loadbot.MaxBots))
	flag.IntVar(&cfg.LobbyConcurrency, "lobby-concurrency", 8, "maximum in-flight lobby transfers; must cover the lobby Ready threshold")
	flag.DurationVar(&cfg.PreparationTimeout, "preparation-timeout", 120*time.Second, "per-bot setup budget including in-flight slot wait; separate from battle duration")
	flag.DurationVar(&cfg.Duration, "duration", 120*time.Second, "per-bot UDP duration after confirmed lobby transfer, including warmup")
	flag.DurationVar(&cfg.Warmup, "warmup", 5*time.Second, "exclude initial per-bot battle time from traffic counts")
	flag.DurationVar(&cfg.Ramp, "ramp", 10*time.Millisecond, "delay between bot setup starts")
	flag.Int64Var(&cfg.Seed, "seed", 1, "repeatable movement/input seed; tickets are server-issued")
	flag.StringVar(&cfg.NamePrefix, "name-prefix", "lobbybot", "synthetic name prefix, at most 43 UTF-8 bytes")
	output := flag.String("output", "", "JSON output path; default stdout; never contains credentials")
	flag.Parse()
	if flag.NArg() != 0 {
		return errors.New("unexpected positional arguments")
	}
	ctx, cancel := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer cancel()
	if *exitOnStdinClose {
		// 親ロビーが終了した場合も対戦Botだけが残らないようにする。
		go func() {
			_, _ = io.Copy(io.Discard, os.Stdin)
			cancel()
		}()
	}
	result, err := lobbybot.Run(ctx, cfg)
	if err != nil {
		return err
	}
	writer := io.Writer(os.Stdout)
	if *output != "" {
		f, err := os.OpenFile(*output, os.O_CREATE|os.O_TRUNC|os.O_WRONLY, 0600)
		if err != nil {
			return err
		}
		defer f.Close()
		writer = f
	}
	if err = json.NewEncoder(writer).Encode(result); err != nil {
		return err
	}
	for _, bot := range result.Bots {
		if !bot.Joined || bot.Error != "" {
			return errors.New("one or more bots did not complete managed admission; inspect the credential-free JSON report")
		}
	}
	return nil
}

// main はロビー経由の負荷試験ボットを実行する。失敗したらエラーを表示して終了コード1で終わる。
func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
