package main

import (
	"context"
	"embed"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"io/fs"
	"log"
	"net"
	"net/http"
	"os"
	"os/exec"
	"os/signal"
	"runtime"
	"time"
)

//go:embed static/*
var assets embed.FS

func handler(ctx context.Context, host string, m *monitor) http.Handler {
	root, _ := fs.Sub(assets, "static")
	mux := http.NewServeMux()
	mux.HandleFunc("GET /favicon.ico", func(w http.ResponseWriter, r *http.Request) {
		w.WriteHeader(http.StatusNoContent)
	})
	mux.Handle("GET /", http.FileServer(http.FS(root)))
	mux.HandleFunc("GET /status", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		_ = json.NewEncoder(w).Encode(m.snapshot())
	})
	mux.HandleFunc("POST /{action}", func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("Origin") != "http://"+host || r.Header.Get("Content-Type") != "application/json" {
			http.Error(w, "この画面から操作してください", 403)
			return
		}
		var req struct {
			Settings settings
			Run      uint64
		}
		dec := json.NewDecoder(http.MaxBytesReader(w, r.Body, 4096))
		dec.DisallowUnknownFields()
		if dec.Decode(&req) != nil || dec.Decode(new(any)) != io.EOF {
			http.Error(w, "設定が不正です", 400)
			return
		}
		action := r.PathValue("action")
		var err error
		if action == "start" {
			err = m.start(ctx, req.Settings)
		} else {
			err = m.control(req.Run, action)
		}
		if err != nil {
			http.Error(w, err.Error(), 409)
			return
		}
		w.WriteHeader(http.StatusNoContent)
	})
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Host != host {
			http.Error(w, "invalid host", 403)
			return
		}
		w.Header().Set("Cache-Control", "no-store")
		w.Header().Set("Content-Security-Policy", "default-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'")
		w.Header().Set("X-Content-Type-Options", "nosniff")
		mux.ServeHTTP(w, r)
	})
}

func main() {
	port := flag.Int("port", 28180, "local monitor HTTP port")
	openBrowser := flag.Bool("open", false, "open the local monitor in the default Windows browser")
	flag.Parse()
	addr := fmt.Sprintf("127.0.0.1:%d", *port)
	listener, err := net.Listen("tcp4", addr)
	if err != nil {
		log.Fatal(err)
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt)
	defer stop()
	m := new(monitor)
	host := listener.Addr().String()
	srv := http.Server{Handler: handler(ctx, host, m), ReadHeaderTimeout: 5 * time.Second, ReadTimeout: 10 * time.Second, WriteTimeout: 10 * time.Second}
	fmt.Printf("BOT Monitor  http://%s/  (Ctrl+C to exit)\n", host)
	if *openBrowser && runtime.GOOS == "windows" {
		go func() {
			if err := exec.Command("rundll32.exe", "url.dll,FileProtocolHandler", "http://"+host+"/").Run(); err != nil {
				log.Print(err)
			}
		}()
	}
	go func() {
		<-ctx.Done()
		_ = srv.Shutdown(context.Background())
	}()
	err = srv.Serve(listener)
	m.shutdown()
	if !errors.Is(err, http.ErrServerClosed) {
		log.Print(err)
	}
}
