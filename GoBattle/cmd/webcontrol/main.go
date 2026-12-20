// webcontrol serves the authenticated browser UI on loopback only.
package main

import (
	"context"
	"errors"
	"flag"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"syscall"
	"time"

	"hkframework/battle/internal/webcontrol"
)

func run() error {
	var c webcontrol.Config
	flag.StringVar(&c.Listen, "listen", "127.0.0.1:42817", "loopback browser backend")
	flag.StringVar(&c.Origin, "origin", "http://127.0.0.1:42817", "exact browser origin; HTTPS for VPN/proxy use")
	flag.StringVar(&c.Upstream, "admin-endpoint", "127.0.0.1:42816", "loopback GoLobby admin or explicitly established SSH forward")
	flag.StringVar(&c.UpstreamHost, "admin-http-host", "127.0.0.1:42816", "original literal loopback admin HTTP authority")
	flag.StringVar(&c.Label, "label", "Ubuntu / remote administration", "operator-visible target label")
	flag.StringVar(&c.LobbyURL, "bot-lobby-url", "", "fixed TLS lobby URL; empty disables bots")
	flag.StringVar(&c.LobbyConnectAddress, "bot-lobby-connect-address", "", "optional loopback TLS transport address; certificate identity stays bot-lobby-url")
	flag.StringVar(&c.BattleHost, "bot-battle-host", "", "optional fixed UDP host override; preserves lobby-assigned port and credential")
	flag.StringVar(&c.MapDirectory, "bot-map-directory", "", "fixed directory of the server maps for match bots; empty uses Data/Maps")
	flag.IntVar(&c.MaxBots, "max-bots", 20, "run ceiling 1..100; no capacity guarantee")
	flag.BoolVar(&c.EnableTerminal, "enable-terminal", false, "opt-in Linux non-root PTY with separate terminal credential")
	flag.StringVar(&c.TerminalDirectory, "terminal-directory", "", "trusted absolute initial terminal directory (required when enabled)")
	flag.Parse()
	if flag.NArg() != 0 {
		return errors.New("unexpected positional arguments")
	}
	c.AdminToken = os.Getenv("HK_LOBBY_ADMIN_TOKEN")
	c.OperatorToken = os.Getenv("HK_WEB_OPERATOR_TOKEN")
	c.ViewerToken = os.Getenv("HK_WEB_VIEWER_TOKEN")
	c.TerminalToken = os.Getenv("HK_WEB_TERMINAL_TOKEN")
	app, err := webcontrol.New(c)
	if err != nil {
		return err
	}
	listener, err := net.Listen("tcp4", c.Listen)
	if err != nil {
		return err
	}
	ctx, cancel := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer cancel()
	httpServer := &http.Server{Handler: app, ReadHeaderTimeout: 3 * time.Second, ReadTimeout: 7 * time.Second, WriteTimeout: 8 * time.Second, IdleTimeout: 30 * time.Second, MaxHeaderBytes: 8192, ErrorLog: log.New(io.Discard, "", 0)}
	done := make(chan error, 1)
	go func() { done <- httpServer.Serve(listener) }()
	fmt.Printf("Web control ready: %s (loopback only). Bots run on this machine.\n", c.Origin)
	select {
	case <-ctx.Done():
	case err = <-done:
	}
	// HTTP draining cannot consume the cleanup budget of hijacked WebSockets,
	// owned PTYs and bots. They need their own fresh deadline even on a slow POST.
	drainCtx, stopDrain := context.WithTimeout(context.Background(), 5*time.Second)
	if httpServer.Shutdown(drainCtx) != nil {
		_ = httpServer.Close()
	}
	stopDrain()
	cleanupCtx, stopCleanup := context.WithTimeout(context.Background(), 10*time.Second)
	defer stopCleanup()
	botErr := app.Close(cleanupCtx)
	if err != nil && !errors.Is(err, http.ErrServerClosed) {
		return err
	}
	return botErr
}
func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
