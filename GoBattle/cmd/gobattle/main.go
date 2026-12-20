// バトルサーバーを起動し、ロビーからの制御入力を受け付けるファイル。

// gobattle は既存 C++ と同じ通信形式で動く Go 戦闘サーバー。
package main

import (
	"bufio"
	"context"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"net"
	"os"
	"os/signal"
	"runtime/trace"
	"strconv"
	"strings"
	"syscall"
	"time"

	"hkframework/battle/protocol"
	"hkframework/battle/server"
	"hkframework/battle/simulation"
)

// run は起動引数・設定・マップを検証してから UDP を開き、戦闘ループへ所有権を渡す。
// 戻り値のエラーは main が終了コード 1 に変換する。途中失敗時も defer で開いた資源を閉じる。
func run() (runErr error) {
	configPath := flag.String("config", "", "optional startup JSON settings; omitted keys keep defaults")
	adminAddress := flag.String("admin-listen", "", "optional local controller HTTP address, literal 127.0.0.1:port only")
	logPath := flag.String("log-file", "", "optional append-only diagnostic log (use a separate path per worker)")
	listen := flag.String("listen", fmt.Sprintf("127.0.0.1:%d", protocol.DefaultServerPort), "UDP listen address (local verification default)")
	mapCatalog := flag.String("map-catalog", "", "trusted map catalog JSON for next-match selection")
	mapPath := flag.String("map", "Data/Maps/Default.hkmap", "existing HKMAP file")
	bodyPath := flag.String("body", "Data/Settings/PlayerBody.hksettings", "existing player body settings")
	maximum := flag.Int("max-players", 20, "maximum connected players, 1..100")
	eventMode := flag.String("combat-events", "quantized", "wire format: quantized")
	stagger := flag.Bool("snapshot-stagger", false, "spread snapshot/event delivery by slot modulo 3")
	bundleEvents := flag.Bool("snapshot-events", false, "fit queued ShotTrace events into snapshot datagrams")
	writeBatch := flag.Bool("write-batch", false, "Linux sendmmsg build uses WriteBatch; other builds use WriteToUDP")
	aoi := flag.Bool("snapshot-aoi", true, "required: select other players by area of interest")
	interest := server.DefaultInterestOptions()
	flag.Float64Var(&interest.NearEnter, "aoi-near-enter", interest.NearEnter, "all-direction entry radius in meters")
	flag.Float64Var(&interest.NearExit, "aoi-near-exit", interest.NearExit, "all-direction exit radius in meters")
	flag.Float64Var(&interest.FarEnter, "aoi-far-enter", interest.FarEnter, "forward cone entry radius in meters (-1 for both far radii: unlimited)")
	flag.Float64Var(&interest.FarExit, "aoi-far-exit", interest.FarExit, "forward cone exit radius in meters (-1 for both far radii: unlimited)")
	flag.Float64Var(&interest.ConeEnterDegrees, "aoi-cone-enter-deg", interest.ConeEnterDegrees, "full entry angle in degrees (set both angles to 0 for circular AOI)")
	flag.Float64Var(&interest.ConeExitDegrees, "aoi-cone-exit-deg", interest.ConeExitDegrees, "full exit angle in degrees (set both angles to 0 for circular AOI)")
	flag.Int64Var(&interest.LingerTicks, "aoi-linger-ticks", interest.LingerTicks, "ticks to keep out-of-range players at lower priority (0 for immediate exit; circular AOI always exits immediately)")
	flag.IntVar(&interest.MaxOthers, "aoi-max-others", interest.MaxOthers, "maximum other players per observer (1..32)")
	delta := flag.Bool("snapshot-delta", true, "required: selective snapshot ACK and entity deltas")
	split := flag.Bool("snapshot-split", false, "split complete entities into independent datagrams")
	royaleFullInterest := flag.Bool("br-full-interest", false, "allow all in-range opponents in battle royale even with a saved AOI limit")
	loadTest := flag.Bool("test-snapshot-first20", false, "TEST ONLY: simulate up to 100, snapshot first 20 by ID; requires metrics, duration, standalone")
	flag.BoolVar(loadTest, "test-snapshot-budget", false, "TEST ONLY: clips complete entities to one packet; permits 100 simulated players")
	testMap := flag.String("test-map", "", "TEST ONLY: flat500 or empty (selected map)")
	testProfile := flag.String("test-profile", "", "TEST ONLY: compact, uniform, groups; replaces spawn placement")
	testSeed := flag.Int64("test-seed", 1, "TEST ONLY: deterministic spawn placement seed")
	tracePath := flag.String("runtime-trace", "", "optional Go runtime trace output (diagnostic overhead; compare separately)")
	metricsPath := flag.String("metrics", "", "optional performance JSON output; disabled when omitted")
	metricsWarmup := flag.Duration("metrics-warmup", 5*time.Second, "exclude initial duration from performance metrics")
	autoStart := flag.Int("auto-start", 0, "start after this many joins; 0 waits")
	duration := flag.Duration("duration", 0, "stop this test process after duration; 0 waits for interrupt")
	publicMaxRTT := flag.Duration("public-max-rtt", server.DefaultPublicMaxRTT, "maximum median of 3 UDP admission responses in lobby-managed matches (0 disables)")
	managed := flag.Bool("lobby-managed", false, "private stdin allocation control; reject unassigned UDP clients")
	port := flag.Int("port", 0, "GoLobby compatibility port on loopback; cannot combine with -listen")
	flag.Parse()
	// GoLobby は worker の stderr を保存しないため、指定時だけ独立したログへ残す。
	diagnostics := io.Writer(os.Stderr)
	startupOutput := io.Writer(os.Stdout)
	if *logPath != "" {
		file, err := os.OpenFile(*logPath, os.O_CREATE|os.O_APPEND|os.O_WRONLY, 0600)
		if err != nil {
			return fmt.Errorf("open log-file: %w", err)
		}
		defer func() {
			if runErr != nil {
				fmt.Fprintln(file, "GoBattle error:", runErr)
			}
			file.Close()
		}()
		diagnostics = file
		startupOutput = io.MultiWriter(os.Stdout, file)
	}
	listenSpecified, portSpecified, configSpecified := false, false, false
	interestSpecified := false
	flag.Visit(func(f *flag.Flag) {
		if strings.HasPrefix(f.Name, "aoi-") {
			interestSpecified = true
		}
		if f.Name == "listen" {
			listenSpecified = true
		}
		if f.Name == "port" {
			portSpecified = true
		}
		if f.Name == "config" {
			configSpecified = true
		}
	})
	// 分割された引数を設定として黙って見落とさない。PowerShell ではオプション全体を引用する。
	if flag.NArg() != 0 {
		return fmt.Errorf("unexpected positional arguments; quote each complete option in PowerShell")
	}
	if configSpecified {
		if *configPath == "" {
			return fmt.Errorf("config path cannot be empty; omit -config to use defaults")
		}
	}
	// 設定読込みはこの一度だけ。失敗時は UDP を開かず、既定値での誤起動を防ぐ。
	settings, err := server.LoadSettings(*configPath)
	if err != nil {
		return err
	}
	if portSpecified {
		if *port < 1 {
			return fmt.Errorf("port must be 1..65535")
		}
		if *port > 65535 {
			return fmt.Errorf("port must be 1..65535")
		}
		// 二つの接続先指定の優先順位を推測せず、曖昧な起動要求として拒否する。
		if listenSpecified {
			return fmt.Errorf("choose either listen or port")
		}
		*listen = net.JoinHostPort("127.0.0.1", strconv.Itoa(*port))
	}
	// 管理モードの開始条件はロビーが所有する。人数だけで入場規則を迂回させない。
	if *managed {
		if *autoStart != 0 {
			return fmt.Errorf("auto-start cannot bypass lobby admission")
		}
	}
	if *duration < 0 {
		return fmt.Errorf("duration cannot be negative")
	}
	if *loadTest {
		if *managed {
			return fmt.Errorf("test-snapshot-first20 cannot use lobby-managed mode")
		}
		if *metricsPath == "" {
			return fmt.Errorf("test-snapshot-first20 requires metrics")
		}
		if *duration <= 0 {
			return fmt.Errorf("test-snapshot-first20 requires a positive duration")
		}
	}
	if *testMap != "" || *testProfile != "" {
		if !*loadTest {
			return fmt.Errorf("test-map/profile requires test-snapshot-first20")
		}
		if *testMap != "" && *testMap != "flat500" {
			return fmt.Errorf("test-map must be flat500")
		}
		if *testProfile == "" {
			*testProfile = "compact"
		}
	}
	// 明示したマップ・身体寸法が読めなければ停止する。別マップへの代替は指紋と衝突を変えてしまう。
	mapBytes, err := os.ReadFile(*mapPath)
	if err != nil {
		return err
	}
	if *testProfile != "" {
		mapBytes, err = simulation.BenchmarkMapSource(mapBytes, *testMap == "flat500", *testProfile, *maximum, *testSeed)
		if err != nil {
			return err
		}
	}
	world, err := simulation.ParseMap(mapBytes)
	if err != nil {
		return err
	}
	body, err := simulation.LoadBody(*bodyPath)
	if err != nil {
		return err
	}
	createBattle := server.New
	if *loadTest {
		createBattle = server.NewLoadTest
	}
	battle, err := createBattle(world, body, *maximum, *autoStart, settings)
	if err != nil {
		return err
	}
	if err := battle.SetPublicMaxRTT(*publicMaxRTT); err != nil {
		return err
	}
	battle.SetDiagnosticOutput(diagnostics)
	if *eventMode != "quantized" {
		return fmt.Errorf("only quantized combat is supported")
	}
	if !*aoi || !*delta {
		return fmt.Errorf("the current protocol requires snapshot-aoi and snapshot-delta")
	}
	if err = battle.SetDeliveryOptions(server.DeliveryOptions{Stagger: *stagger, Events: *bundleEvents, Batch: *writeBatch, AOI: *aoi, Split: *split, Delta: *delta, BattleRoyaleFullInterest: *royaleFullInterest}); err != nil {
		return err
	}
	if interestSpecified {
		if err = battle.SetInterestOptions(interest); err != nil {
			return err
		}
	}
	if *metricsPath != "" {
		file, metricsErr := os.Create(*metricsPath)
		if metricsErr != nil {
			return metricsErr
		}
		defer file.Close()
		if metricsErr = battle.EnableMetrics(file, *metricsWarmup); metricsErr != nil {
			return metricsErr
		}
	}
	if err = battle.SetMapSource(mapBytes, body); err != nil {
		return err
	}
	if *mapCatalog != "" {
		if err = battle.LoadMapCatalog(*mapCatalog, body); err != nil {
			return err
		}
	}
	address, err := net.ResolveUDPAddr("udp", *listen)
	if err != nil {
		return err
	}
	connection, err := net.ListenUDP("udp", address)
	if err != nil {
		return err
	}
	defer connection.Close()
	if *adminAddress != "" {
		// 管理用秘密値は起動ごとの環境変数だけで受け取る。参加券や設定JSONには保存しない。
		admin, adminError := battle.StartAdmin(*adminAddress, os.Getenv("HK_BATTLE_ADMIN_TOKEN"))
		if adminError != nil {
			return adminError
		}
		defer admin.Close()
		fmt.Fprintf(startupOutput, "GoBattle admin=%s instance=%s runtime-only\n", admin.Address(), admin.InstanceID())
	}
	ctx, cancel := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer cancel()
	if *duration > 0 {
		var stop context.CancelFunc
		ctx, stop = context.WithTimeout(ctx, *duration)
		defer stop()
	}
	if *managed {
		// 受信側は文字列を渡すだけにする。ゲーム状態の変更は Run の同じ goroutine で行う。
		commands := make(chan string, 16)
		battle.EnableLobby(commands, os.Stdout)
		go func() {
			defer close(commands)
			readLobbyCommands(ctx, os.Stdin, commands)
		}()
	}
	encodedSettings, err := json.Marshal(settings)
	if err != nil {
		return err
	}
	if *loadTest {
		fmt.Fprintln(diagnostics, "TEST ONLY: snapshot contains first 20 IDs; other players are simulated but excluded from snapshot traffic")
	}
	if *tracePath != "" {
		file, traceErr := os.Create(*tracePath)
		if traceErr != nil {
			return traceErr
		}
		defer file.Close()
		if traceErr = trace.Start(file); traceErr != nil {
			return traceErr
		}
		defer trace.Stop()
	}
	// 計測出力も含めた準備の成功後に起動行を出す。失敗したプロセスへボットを接続させない。
	if _, err = fmt.Fprintf(startupOutput, "GoBattle development UDP=%s map=%s fingerprint=%016x tick=60Hz config=%q settings=%s\n", connection.LocalAddr(), *mapPath, world.Fingerprint(body), *configPath, encodedSettings); err != nil {
		return err
	}
	return battle.Run(ctx, connection)
}

// readLobbyCommands はロビーから標準入力で届く制御コマンドを1行ずつ commands へ送る。長すぎる行は読み捨てる。
func readLobbyCommands(ctx context.Context, input io.Reader, commands chan<- string) {
	// Scannerは過長行で回復不能になる。固定長Readerで行末まで捨て、次の要求を残す。
	reader := bufio.NewReaderSize(input, server.LobbyControlMaxLine+2)
	isOversized := false
	for {
		if ctx.Err() != nil {
			return
		}
		fragment, err := reader.ReadSlice('\n')
		if err == bufio.ErrBufferFull {
			isOversized = true
			continue
		}
		line := strings.TrimSuffix(strings.TrimSuffix(string(fragment), "\n"), "\r")
		if !isOversized {
			if len(line) <= server.LobbyControlMaxLine {
				if len(fragment) > 0 {
					select {
					case commands <- line:
					case <-ctx.Done():
						return
					}
				}
			}
		}
		isOversized = false
		if err != nil {
			return
		}
	}
}

// main はバトルサーバーを起動する。起動に失敗したらエラーを表示して終了コード1で終わる。
func main() {
	// 起動時の不備は既定値へ黙って置き換えず、終了コードで呼出し側にも伝える。
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
