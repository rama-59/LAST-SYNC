package main

import (
	"bufio"
	"context"
	"errors"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"time"
)

const privateURL = "tcp://127.0.0.1:28181"

// 専用ロビーは実行ごとに作り直す。起動済みの別プロセスを誤って使わないように
// この子プロセス自身の起動完了ログを待ち、終了時は標準入力のEOFでワーカーも解放する。
func startPrivateLobby(ctx context.Context) (func(), error) {
	exe, err := os.Executable()
	if err != nil {
		return nil, err
	}
	base := filepath.Join("Artifacts", "GoBattle", "measurements")
	if err = os.MkdirAll(base, 0755); err != nil {
		return nil, err
	}
	dir, err := os.MkdirTemp(base, "bot-monitor-")
	if err != nil {
		return nil, err
	}
	log, err := os.Create(filepath.Join(dir, "lobby.log"))
	if err != nil {
		return nil, err
	}
	bin := func(name string) string {
		if runtime.GOOS == "windows" {
			name += ".exe"
		}
		return filepath.Join(filepath.Dir(exe), name)
	}
	root, err := os.Getwd()
	if err != nil {
		log.Close()
		return nil, err
	}
	cmd := exec.Command(bin("hklobby"), "-listen=", "-tcp-listen=127.0.0.1:28181", "-tcp-max-connections-per-ip=100",
		"-exit-on-stdin-close", "-battle-royale-bot=", "-worker="+bin("gobattle"), "-worker-dir="+root, "-advertise-host=127.0.0.1",
		"-base-port=28190", "-workers=4", "-capacity=100", "-threshold=2",
		"-map-catalog="+filepath.Join(root, "Data", "Maps", "server-catalog.json"),
		"-map-policy="+filepath.Join(dir, "maps.jsonl"), "-chat-log="+filepath.Join(dir, "chat.jsonl"),
		"-admin-audit="+filepath.Join(dir, "audit.jsonl"), "-replay-dir=",
		"-worker-arg=--lobby-managed", "-worker-arg=--port={port}", "-worker-arg=-max-players=100")
	input, err := cmd.StdinPipe()
	if err != nil {
		log.Close()
		return nil, err
	}
	stderr, err := cmd.StderrPipe()
	if err != nil {
		input.Close()
		log.Close()
		return nil, err
	}
	cmd.Stdout = log
	if err = cmd.Start(); err != nil {
		input.Close()
		log.Close()
		return nil, err
	}
	ready, done := make(chan struct{}), make(chan struct{})
	go func() {
		defer close(done)
		defer log.Close()
		lines := bufio.NewScanner(io.TeeReader(stderr, log))
		for lines.Scan() {
			if strings.Contains(lines.Text(), "GoLobby ready TCP=127.0.0.1:28181 ") {
				close(ready)
				break
			}
		}
		_, _ = io.Copy(log, stderr)
		_ = cmd.Wait()
	}()
	stop := func() {
		_ = input.Close()
		select {
		case <-done:
		case <-time.After(10 * time.Second):
			_ = cmd.Process.Kill()
			<-done
		}
	}
	select {
	case <-ready:
		return stop, nil
	case <-ctx.Done():
		stop()
		return nil, ctx.Err()
	case <-done:
		stop()
		return nil, errors.New("専用ロビーの起動失敗。ポート28181と " + filepath.Join(dir, "lobby.log") + " を確認してください")
	case <-time.After(10 * time.Second):
		stop()
		return nil, errors.New("専用ロビーの起動がタイムアウトしました")
	}
}
