// ロビーサーバーの起動引数を読み取り、サービスを起動するファイル。

// ロビーサーバーの起動点。引数からProviderとHTTP/TCP窓口を構成し、停止時に所有リソースを回収する。
package main

import (
	"context"
	"crypto/tls"
	"errors"
	"flag"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"net/netip"
	"os"
	"os/signal"
	"path/filepath"
	"strings"
	"syscall"
	"time"

	lobby "hkframework/lobby"
)

// argumentsはflag.Valueを実装し、複数のworker-argを指定順に受け取る。
type arguments []string

// Stringはflagパッケージが表示する、繰り返し指定可能なワーカー引数の説明を返す。
func (a *arguments) String() string { return "worker argument (repeatable)" }

// Setはworker-argを指定順に蓄積し、子プロセスへ渡す引数列を作る。
func (a *arguments) Set(s string) error {
	*a = append(*a, s)
	return nil
}

// mainは終了処理をrunに任せ、その結果が失敗なら標準エラー出力と終了コードで通知する。
func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

// runは設定検証、保存先とProviderの準備、窓口の起動を順に行う。停止シグナルか受付障害で全体を終了する。
func run() (runErr error) {
	cfg := lobby.DefaultConfig()
	// TCP固有の期限・周期は設定に分離し、既存の戦闘予約設定と混同しない。
	tcpConfig := lobby.DefaultTCPConfig()
	flag.BoolVar(&tcpConfig.ProxyProtocol, "tcp-proxy-protocol", false, "require PROXY v1 from trusted 127.0.0.1 nginx on loopback-only TCP listener")
	tcpListenAddress := flag.String("tcp-listen", "127.0.0.1:8081", "TCP lobby listen address (empty disables TCP; remote access requires TLS)")
	tcpTLSCertificate := flag.String("tcp-tls-cert", "", "TCP TLS certificate chain PEM (requires -tcp-tls-key)")
	tcpTLSKey := flag.String("tcp-tls-key", "", "TCP TLS private key PEM (requires -tcp-tls-cert)")
	flag.DurationVar(&tcpConfig.TLSHandshakeTimeout, "tcp-tls-handshake-timeout", tcpConfig.TLSHandshakeTimeout, "TLS establishment deadline, separate from valid packet receive timeout")
	chatLogPath := flag.String("chat-log", "lobby-chat.jsonl", "permanent TCP chat journal (admin-only paged history)")
	flag.StringVar(&cfg.ReplayDirectory, "replay-dir", "", "completed match replay archive (default beside chat-log; explicit empty disables)")
	flag.DurationVar(&tcpConfig.ReceiveTimeout, "tcp-receive-timeout", tcpConfig.ReceiveTimeout, "valid TCP packet receive timeout")
	flag.DurationVar(&tcpConfig.PingInterval, "tcp-ping-interval", tcpConfig.PingInterval, "server TCP ping interval")
	flag.DurationVar(&tcpConfig.WriteTimeout, "tcp-write-timeout", tcpConfig.WriteTimeout, "TCP write deadline")
	flag.IntVar(&tcpConfig.SendQueue, "tcp-send-queue", tcpConfig.SendQueue, "bounded outbound frames per TCP connection")
	flag.IntVar(&tcpConfig.ChatUringWorkers, "experimental-chat-uring", 0, "Linux liburing build only: batch public chat sends with 1..16 rings (0 = ordinary TCP writes)")
	flag.IntVar(&tcpConfig.MaxConnections, "tcp-max-connections", tcpConfig.MaxConnections, "maximum simultaneous TCP connections including pending handshakes")
	flag.IntVar(&tcpConfig.MaxConnectionsPerIP, "tcp-max-connections-per-ip", tcpConfig.MaxConnectionsPerIP, "maximum simultaneous TCP connections per source IP (PROXY source in proxy mode)")
	flag.DurationVar(&tcpConfig.JoinTimeout, "tcp-join-timeout", tcpConfig.JoinTimeout, "absolute deadline to complete TCP JOIN; PONG does not extend it")

	listen := flag.String("listen", "127.0.0.1:8080", "HTTP listen address (empty disables legacy HTTP)")
	cert := flag.String("tls-cert", "", "TLS certificate")
	key := flag.String("tls-key", "", "TLS key")
	adminListen := flag.String("admin-listen", "", "separate loopback admin endpoint (disabled by default)")
	matchPolicyPath := flag.String("match-policy", "", "durable next-match settings journal (disabled when empty)")
	networkPolicyPath := flag.String("network-policy", "", "durable next-match GoBattle network settings journal (disabled when empty)")
	trafficDirectory := flag.String("traffic-dir", "", "bounded private traffic capture spool (disabled when empty)")
	mapCatalog := flag.String("map-catalog", "", "trusted catalog shared by all workers; enables map selection")
	mapPolicy := flag.String("map-policy", "lobby-map-policy.jsonl", "durable map selection journal")
	auditPath := flag.String("admin-audit", "lobby-admin-audit.jsonl", "append-only admin operation journal; never automatically rotated")
	executable := flag.String("worker", "", "GoBattle executable")
	demoBot := flag.String("demo-bot", "", "local presentation only: lobbybot executable to fill selected modes after 20s")
	battleRoyaleBot := flag.String("battle-royale-bot", os.Getenv("HK_BATTLE_ROYALE_BOT"), "lobbybot executable to fill battle royale matches after 20s")
	botMapDirectory := flag.String("battle-royale-bot-map-directory", os.Getenv("HK_BATTLE_ROYALE_BOT_MAP_DIRECTORY"), "battle royale bot map directory containing server-catalog.json")
	botBattleHost := flag.String("battle-royale-bot-host", os.Getenv("HK_BATTLE_ROYALE_BOT_HOST"), "optional battle endpoint host override for battle royale bots")
	fleetLimits := flag.String("fleet-limits", "", "persistent per-VM match limits (default beside admin-audit)")
	vmConfigPath := flag.String("vm-config", "", "existing Ubuntu VM/relay configuration (exclusive with -worker)")
	dir := flag.String("worker-dir", "", "worker working directory")
	host := flag.String("advertise-host", "127.0.0.1", "worker host advertised to clients")
	port := flag.Int("base-port", 27015, "first worker UDP port")
	var args arguments
	flag.Var(&args, "worker-arg", "worker argument; {port} expands to allocated port (repeatable)")
	flag.IntVar(&cfg.Threshold, "threshold", cfg.Threshold, "ready count needed to allocate")
	flag.IntVar(&cfg.Capacity, "capacity", cfg.Capacity, "match capacity")
	flag.IntVar(&cfg.MaxMatches, "workers", cfg.MaxMatches, "local worker count")
	flag.DurationVar(&cfg.Wait, "wait", cfg.Wait, "first connection start delay")
	flag.DurationVar(&cfg.Extension, "extension", cfg.Extension, "additional sticky delay when initial cohort shrinks")
	flag.DurationVar(&cfg.Load, "load", cfg.Load, "worker load duration")
	flag.DurationVar(&cfg.PrepareTimeout, "prepare-timeout", cfg.PrepareTimeout, "worker preparation timeout")
	flag.DurationVar(&cfg.AssignmentTimeout, "assignment-timeout", cfg.AssignmentTimeout, "maximum wait for an assigned client to connect")
	flag.DurationVar(&cfg.SessionTTL, "session-ttl", cfg.SessionTTL, "expiry of untouched unassociated sessions")
	flag.IntVar(&cfg.MaxSessions, "max-sessions", cfg.MaxSessions, "maximum in-memory sessions")
	logPath := flag.String("log-file", "", "append diagnostics to this file instead of stderr")
	exitOnStdinClose := flag.Bool("exit-on-stdin-close", false, "shut down gracefully when stdin reaches EOF (launcher-owned lifetime)")
	flag.Parse()
	if *logPath != "" {
		logFile, openErr := os.OpenFile(*logPath, os.O_WRONLY|os.O_CREATE|os.O_APPEND, 0o644)
		if openErr != nil {
			return fmt.Errorf("open log file: %w", openErr)
		}
		log.SetOutput(logFile)
		// 起動失敗も含めて、所有者のランチャーが同じファイルから理由を読めるようにする。
		defer func() {
			if runErr != nil {
				log.Print(runErr)
			}
			log.Print("GoLobby stopped")
			_ = logFile.Close()
		}()
	}
	explicit := map[string]bool{}
	flag.Visit(func(f *flag.Flag) { explicit[f.Name] = true })
	if *demoBot != "" {
		address, err := netip.ParseAddrPort(*tcpListenAddress)
		if err != nil || address.Port() == 0 || !address.Addr().IsLoopback() || *tcpTLSCertificate != "" ||
			tcpConfig.ProxyProtocol || *vmConfigPath != "" || *host != "127.0.0.1" || *executable == "" {
			return errors.New("-demo-bot requires a local worker and a plain loopback TCP listener with a fixed port")
		}
		if *mapCatalog == "" || cfg.Threshold != cfg.Capacity || cfg.Capacity > 100 {
			return errors.New("-demo-bot requires -map-catalog and matching threshold/capacity up to 100")
		}
		botPath, err := filepath.Abs(*demoBot)
		if err != nil {
			return err
		}
		if info, err := os.Stat(botPath); err != nil || !info.Mode().IsRegular() {
			return errors.New("missing demo lobbybot executable")
		}
		cfg.DemoBots = matchBotRunner(botPath, *dir, "tcp://"+address.String(), "", "")
	}
	if *battleRoyaleBot != "" {
		if *demoBot != "" {
			return errors.New("-battle-royale-bot cannot be combined with -demo-bot")
		}
		address, err := netip.ParseAddrPort(*tcpListenAddress)
		if err != nil || address.Port() == 0 || !address.Addr().IsLoopback() || *tcpTLSCertificate != "" ||
			*tcpTLSKey != "" || tcpConfig.ProxyProtocol {
			return errors.New("-battle-royale-bot requires a plain loopback TCP listener with a fixed port")
		}
		if *mapCatalog == "" || *botMapDirectory == "" {
			return errors.New("-battle-royale-bot requires -map-catalog and -battle-royale-bot-map-directory")
		}
		botPath, err := filepath.Abs(*battleRoyaleBot)
		if err != nil {
			return err
		}
		if info, err := os.Stat(botPath); err != nil || !info.Mode().IsRegular() {
			return errors.New("missing battle royale lobbybot executable")
		}
		mapDirectory, err := filepath.Abs(*botMapDirectory)
		if err != nil {
			return err
		}
		if info, err := os.Stat(filepath.Join(mapDirectory, "server-catalog.json")); err != nil || !info.Mode().IsRegular() {
			return errors.New("missing battle royale bot map catalog")
		}
		cfg.BattleRoyaleBots = matchBotRunner(botPath, *dir, "tcp://"+address.String(), mapDirectory, *botBattleHost)
	}
	if !explicit["replay-dir"] {
		// systemdの書き込み可能なStateDirectoryなど、既存チャット保存先に合わせます。
		cfg.ReplayDirectory = filepath.Join(filepath.Dir(*chatLogPath), "lobby-replays")
	}
	if *tcpListenAddress == "" {
		if *tcpTLSCertificate != "" {
			// 設定した証明書を使わず運転する誤解を防ぐため、無効な窓口への指定を拒否する。
			return errors.New("TCP TLS requires an enabled -tcp-listen")
		}
		if *tcpTLSKey != "" {
			// TCPが無効な状態では、秘密鍵だけの設定も使用先がない。
			return errors.New("TCP TLS requires an enabled -tcp-listen")
		}
	} else {
		var tlsError error
		tcpConfig.TLSConfig, tlsError = lobby.LoadTCPTLSConfig(*tcpTLSCertificate, *tcpTLSKey)
		if tlsError != nil {
			// Providerやログ保存先に副作用を起こす前に、証明書の不備を返す。
			return tlsError
		}
		if listenError := lobby.ValidateTCPListen(*tcpListenAddress, tcpConfig.TLSConfig != nil); listenError != nil {
			// 公開向けの平文ソケットを実際に開く前に設定を拒否する。
			return listenError
		}
		if tcpConfig.TLSConfig != nil {
			if tcpConfig.TLSHandshakeTimeout <= 0 {
				// TLS確立を無期限に待つ設定は、受付開始前に拒否する。
				return errors.New("TCP TLS handshake timeout must be positive")
			}
		}
	}

	// TCPが有効なら、保存できることを受付前に確認する。終了時は接続を先に閉じる。
	if *tcpListenAddress != "" {
		chatStore, openError := lobby.OpenTCPChatStore(*chatLogPath)
		if openError != nil {
			// 書き込み権限や破損の問題を、保存なしの運転へ置き換えない。
			return fmt.Errorf("open TCP chat journal: %w", openError)
		}
		tcpConfig.ChatStore = chatStore
		defer chatStore.Close()
	}
	if *listen != "" {
		if err := lobby.ValidateListen(*listen, *cert, *key); err != nil {
			return err
		}
	}
	if *listen == "" {
		if *tcpListenAddress == "" {
			// 両方無効だと接続を一切受け付けないため、Provider起動前に設定ミスを返す。
			return fmt.Errorf("at least one lobby listener is required")
		}
	}
	var p lobby.Provider
	var err error
	if *vmConfigPath != "" {
		if *executable != "" {
			// VM管理とローカル起動を併用すると所有者が曖昧になるため、設定を拒否する。
			return fmt.Errorf("-vm-config cannot use local -worker or worker-arg")
		}

		if len(args) != 0 {
			// ローカルプロセス用引数は既存VMの起動契約へ渡せないため、ここで止める。
			return fmt.Errorf("-vm-config cannot use local -worker or worker-arg")
		}

		vmConfigs, loadErr := lobby.LoadVMConfigs(*vmConfigPath)
		if loadErr != nil {
			return loadErr
		}
		if !explicit["workers"] {
			cfg.MaxMatches = len(vmConfigs)
		}
		if cfg.MaxMatches < 1 || cfg.MaxMatches > len(vmConfigs) {
			return errors.New("VM workers must fit configured pool")
		}
		if !explicit["prepare-timeout"] {
			cfg.PrepareTimeout = time.Duration(len(vmConfigs)) * 90 * time.Second
		}
		pool, poolErr := lobby.NewVMPool(vmConfigs)
		if poolErr != nil {
			return poolErr
		}
		path := *fleetLimits
		if path == "" {
			path = filepath.Join(filepath.Dir(*auditPath), "lobby-fleet-limits.json")
		}
		if err = pool.OpenFleetLimits(path); err != nil {
			pool.Close()
			return err
		}
		p = pool
	} else {
		if *executable == "" {
			return fmt.Errorf("-worker or -vm-config is required")
		}
		if len(args) == 0 {
			args = arguments{"--lobby-managed", "--port={port}"}
		}
		// Resolve before worker-dir is applied; host and local workers share IDs.
		if *mapCatalog != "" {
			absolute, pathErr := filepath.Abs(*mapCatalog)
			if pathErr != nil {
				return pathErr
			}
			for _, arg := range args {
				if strings.TrimLeft(strings.SplitN(arg, "=", 2)[0], "-") == "map-catalog" {
					return errors.New("use lobby -map-catalog, not worker-arg map-catalog")
				}
			}
			args = append(args, "--map-catalog="+absolute)
		}
		p, err = lobby.NewLocalProvider(lobby.ProcessConfig{Executable: *executable, Args: args, Directory: *dir, Host: *host, BasePort: *port, Count: cfg.MaxMatches})
	}
	if err != nil {
		return err
	}
	var maps *lobby.MapPolicyStore
	if *mapCatalog != "" {
		maps, err = lobby.OpenMapPolicy(*mapCatalog, *mapPolicy)
		if err != nil {
			p.Close()
			return err
		}
		defer maps.Close()
	}
	l, err := lobby.New(cfg, p)
	if err != nil {
		p.Close()
		return err
	}
	l.SetMapPolicy(maps)
	if *trafficDirectory != "" {
		store, openErr := lobby.OpenTrafficStore(*trafficDirectory)
		if openErr != nil {
			l.Close()
			return openErr
		}
		defer store.Close()
		if openErr = l.SetTrafficStore(store); openErr != nil {
			l.Close()
			return openErr
		}
	}
	if *networkPolicyPath != "" {
		policy, policyErr := lobby.OpenNetworkPolicy(*networkPolicyPath)
		if policyErr != nil {
			l.Close()
			return policyErr
		}
		defer policy.Close()
		if policyErr = l.SetNetworkPolicy(policy); policyErr != nil {
			l.Close()
			return policyErr
		}
	}
	if *matchPolicyPath != "" {
		matchPolicy, policyErr := lobby.OpenMatchPolicy(*matchPolicyPath, cfg)
		if policyErr != nil {
			l.Close()
			return policyErr
		}
		defer matchPolicy.Close()
		if policyErr = l.SetMatchPolicy(matchPolicy); policyErr != nil {
			l.Close()
			return policyErr
		}
	}
	defer func() {
		if err := l.Close(); err != nil {
			log.Print("[VM] provider shutdown failed; inspect retained resources")
			runErr = errors.Join(runErr, errors.New("provider shutdown failed; resources retained"))
		}
	}()
	if *adminListen != "" {
		token := os.Getenv("HK_LOBBY_ADMIN_TOKEN")
		if credentialDir := os.Getenv("CREDENTIALS_DIRECTORY"); credentialDir != "" {
			credential, readErr := os.ReadFile(filepath.Join(credentialDir, "lobby-admin-token"))
			if readErr != nil {
				return errors.New("cannot read lobby admin credential")
			}
			token = strings.TrimSpace(string(credential))
		}
		admin, adminErr := l.StartAdmin(*adminListen, token, *auditPath)
		if adminErr != nil {
			return adminErr
		}
		defer admin.Close()
	}
	server := &http.Server{Addr: *listen, Handler: l.Handler(), ReadHeaderTimeout: 5 * time.Second, ReadTimeout: 10 * time.Second, WriteTimeout: 10 * time.Second, IdleTimeout: 30 * time.Second, MaxHeaderBytes: 8192, ErrorLog: log.New(io.Discard, "", 0), TLSConfig: &tls.Config{MinVersion: tls.VersionTLS12}}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	if *exitOnStdinClose {
		// Windowsでは非表示のプロセスへCtrl+Cを送れない。所有者が標準入力を閉じたら同じ停止処理へ進む。
		// 所有者のウィンドウが閉じられた場合もOSがパイプを閉じるため、ロビーとワーカーが残らない。
		go func() {
			_, _ = io.Copy(io.Discard, os.Stdin)
			log.Print("GoLobby stdin closed; shutting down")
			stop()
		}()
	}
	// HTTPとTCPは同じLobby/Providerを共有する。TCP専用の戦闘起動機構は作らない。
	var tcpServer *lobby.TCPServer
	if *tcpListenAddress != "" {
		tcpServer, err = lobby.NewTCPServer(l, tcpConfig)
		if err != nil {
			// 保存先とTCP設定を確定できなければ、待ち受けを開始しない。
			return err
		}
		defer tcpServer.Close()
	}

	// 全リスナーを先に確保し、ポート使用中などの起動失敗を受信開始前に検出する。
	var tcpListener net.Listener
	if *tcpListenAddress != "" {
		tcpListener, err = net.Listen("tcp", *tcpListenAddress)
		if err != nil {
			// bindできなければ半端にHTTPだけを動かさず、起動全体を失敗させる。
			return err
		}
		defer tcpListener.Close()
	}
	var httpListener net.Listener
	if *listen != "" {
		httpListener, err = net.Listen("tcp", *listen)
		if err != nil {
			return err
		}
		defer httpListener.Close()
	}

	// 最大2つのServeの終了を受け取る。終了処理中も送信側goroutineを詰まらせない。
	log.Printf("GoLobby ready TCP=%s HTTP=%s", *tcpListenAddress, *listen)

	listenerResults := make(chan error, 2)
	if tcpListener != nil {
		go func() { listenerResults <- tcpServer.Serve(tcpListener) }()
	}
	if httpListener != nil {
		go func() {
			var serveErr error
			if *cert != "" {
				serveErr = server.ServeTLS(httpListener, *cert, *key)
			} else {
				serveErr = server.Serve(httpListener)
			}
			listenerResults <- serveErr
		}()
	}
	// 停止シグナルか、どちらかのリスナー障害で両方の受付を終了する。
	select {
	case <-ctx.Done():
	case err = <-listenerResults:
	}
	// HTTPは処理中の要求に猶予を与え、TCPは全接続の終了を待ってからProviderを閉じる。
	shutdownContext, cancelShutdown := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancelShutdown()
	_ = server.Shutdown(shutdownContext)
	if tcpServer != nil {
		// HTTP専用起動ではTCPの所有物がないため、生成した場合だけ終了する。
		_ = tcpServer.Close()
	}
	if errors.Is(err, http.ErrServerClosed) {
		// HTTPの明示的な終了は起動・運用障害として報告しない。
		return nil
	}
	if errors.Is(err, net.ErrClosed) {
		// TCPリスナーの明示的な終了も正常終了として扱う。
		return nil
	}
	return err
}
