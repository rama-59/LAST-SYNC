// VM 上のワーカーへの接続、割り当てと解放を担当するファイル。

// 既存Ubuntu VMの管理情報を照合し、SSH経由でC++ワーカーを利用する。
// 管理APIの接続先と、プレイヤーへ通知する公開UDP接続先は分離する。
package lobby

import (
	"context"
	"encoding/json"
	"errors"
	"io"
	"net"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"time"
)

// VMConfigは内部のUbuntu VM管理APIが所有する既存ルームを1つ指定する。
// 対象の消失・変更時は失敗とし、ローカルプロセスへ自動的に切り替えない。
type VMConfig struct {
	VMID                string `json:"vm_id,omitempty"`
	Role                string `json:"role,omitempty"`
	InitialLimit        *int   `json:"initial_limit,omitempty"`
	LegacyURL           string `json:"legacy_url"`                      // VM 管理 API のベース URL。
	TokenFile           string `json:"token_file"`                      // VM 管理 API の認証トークンを書いたファイル。
	RoomID              string `json:"room_id"`                         // 使用するルーム（VM）の ID。
	GuestHost           string `json:"guest_host"`                      // VM ゲストの IPv4 アドレス（SSH 接続先）。
	RelayHost           string `json:"relay_host"`                      // UDP を中継するリレーのプライベート IPv4 アドレス。
	GuestUser           string `json:"guest_user"`                      // SSH のユーザー名。
	IdentityFile        string `json:"identity_file"`                   // SSH の秘密鍵ファイル。
	KnownHostsFile      string `json:"known_hosts_file"`                // SSH の known_hosts ファイル。
	PublicHost          string `json:"public_host"`                     // クライアントへ通知する公開ホスト。
	PublicPort          int    `json:"public_port"`                     // クライアントへ通知する公開 UDP ポート。
	ManagePower         bool   `json:"manage_power,omitempty"`          // VM の電源を自動で起動・停止するなら true。
	DomainUUID          string `json:"domain_uuid,omitempty"`           // 電源管理に使う libvirt ドメインの UUID。
	IdleShutdownSeconds int    `json:"idle_shutdown_seconds,omitempty"` // 試合がない状態が続いたら VM を停止するまでの秒数。
}

// LoadVMConfigはVM設定JSONを読み込む。未知の項目や後続JSONも拒否し、設定ミスを見逃さない。
func LoadVMConfig(_path string) (VMConfig, error) {
	var cfg VMConfig
	file, err := os.Open(_path)
	if err != nil {
		return cfg, errors.New("cannot open VM configuration")
	}
	defer file.Close()
	decoder := json.NewDecoder(io.LimitReader(file, 65537))
	decoder.DisallowUnknownFields()
	if err = decoder.Decode(&cfg); err != nil {
		return cfg, errors.New("invalid VM configuration JSON")
	}
	var extra any
	if decoder.Decode(&extra) != io.EOF {
		return cfg, errors.New("trailing VM configuration data")
	}
	return cfg, nil
}

// VMProviderはローカル起動と同じ標準入出力の応答確認をSSH越しに使用する。
// ゲスト側ヘルパーはSSH終了までUDP/54000を占有し、終了時に既存の単独サービスを復元する。
// RESETでは次の試合に備えてVMとストリームを残し、ディスクやVM定義は削除しない。
type VMProvider struct {
	cfg     VMConfig        // VM の設定。
	process *LocalProvider  // SSH 越しにワーカーを起動・操作するプロバイダー。
	client  *http.Client    // VM 管理 API 用の HTTP クライアント。
	power   *vmPowerManager // 電源管理（無効なら nil）。
}

// VM利用権のラッパーを越えて、対応済みworkerの管理窓口だけを中継する。
type vmAdminWorker interface {
	Admin(context.Context, string, string, []byte) (int, []byte, error)
}

// forwardVMWorkerAdmin はワーカーが管理 API に対応していれば要求を中継する。
func forwardVMWorkerAdmin(ctx context.Context, worker Worker, method, path string, body []byte) (int, []byte, error) {
	admin, ok := worker.(vmAdminWorker)
	if !ok {
		return http.StatusServiceUnavailable, nil, errors.New("worker administration unavailable")
	}
	return admin.Admin(ctx, method, path, body)
}

// NewVMProviderは固定した管理API・VM・公開接続先・認証ファイルを検証し、ホスト鍵検証を必須にしたSSH起動設定を作る。
func NewVMProvider(_cfg VMConfig) (*VMProvider, error) {
	if err := validateFleetConfig(_cfg); err != nil {
		return nil, err
	}
	paths := []string{_cfg.IdentityFile, _cfg.KnownHostsFile}
	command := "sudo -n -- /opt/hk-lobby-worker/RunManagedVmWorker.sh"
	if _cfg.VMID == "" {
		legacy, err := url.Parse(_cfg.LegacyURL)
		if err != nil || legacy.Scheme != "http" || legacy.User != nil ||
			legacy.RawQuery != "" || legacy.Fragment != "" ||
			(legacy.Path != "" && legacy.Path != "/") {
			return nil, errors.New("legacy API must be a literal loopback HTTP origin")
		}
		ip := net.ParseIP(legacy.Hostname())
		if ip == nil || !ip.IsLoopback() {
			return nil, errors.New("legacy API must be a literal loopback HTTP origin")
		}
		relay := net.ParseIP(_cfg.RelayHost).To4()
		if relay == nil || !relay.IsPrivate() {
			return nil, errors.New("invalid relay address")
		}
		paths = append(paths, _cfg.TokenFile)
	} else {
		command = "sudo -n -- /opt/hk-gobattle-worker/RunManagedGoBattleWorker.sh {port}"
	}
	guest := net.ParseIP(_cfg.GuestHost).To4()
	public := net.ParseIP(_cfg.PublicHost)
	if !hexToken(_cfg.RoomID, 16) || guest == nil ||
		guest[0] != 192 || guest[1] != 168 || guest[2] != 122 || guest[3] == 0 || guest[3] == 255 ||
		!regexp.MustCompile(`^[a-z_][a-z0-9_-]{0,31}$`).MatchString(_cfg.GuestUser) ||
		public == nil || !public.IsGlobalUnicast() || public.IsPrivate() ||
		(_cfg.PublicPort < 55001 || _cfg.PublicPort > 55009) {
		return nil, errors.New("invalid existing VM endpoint configuration")
	}
	for _, path := range paths {
		if !filepath.IsAbs(path) {
			return nil, errors.New("VM credential paths must be absolute")
		}
		info, statErr := os.Stat(path)
		if statErr != nil || !info.Mode().IsRegular() {
			return nil, errors.New("VM credential file is unavailable")
		}
	}
	_cfg.LegacyURL = strings.TrimRight(_cfg.LegacyURL, "/")
	args := []string{"-F", "/dev/null", "-T", "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=yes",
		"-o", "ConnectTimeout=10", "-o", "ServerAliveInterval=5", "-o", "ServerAliveCountMax=2",
		"-o", "IdentitiesOnly=yes", "-o", "UserKnownHostsFile=" + _cfg.KnownHostsFile,
		"-i", _cfg.IdentityFile, _cfg.GuestUser + "@" + _cfg.GuestHost,
		command}
	process, err := NewLocalProvider(ProcessConfig{Executable: "ssh", Args: args,
		Host: _cfg.PublicHost, BasePort: _cfg.PublicPort, Count: 1})
	if err != nil {
		return nil, err
	}
	// 管理用Bearerを別の接続先へ転送しないよう、環境プロキシとリダイレクト追従を無効にする。
	transport := &http.Transport{Proxy: nil, MaxIdleConnsPerHost: 1, IdleConnTimeout: 30 * time.Second}
	client := &http.Client{Transport: transport, Timeout: 5 * time.Second,
		CheckRedirect: func(_req *http.Request, _via []*http.Request) error { return http.ErrUseLastResponse }}
	provider := &VMProvider{cfg: _cfg, process: process, client: client}
	if _cfg.ManagePower {
		if !regexp.MustCompile(`^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$`).MatchString(_cfg.DomainUUID) || _cfg.IdleShutdownSeconds < 0 || _cfg.IdleShutdownSeconds > 86400 {
			process.Close()
			return nil, errors.New("invalid pinned VM power configuration")
		}
		grace := _cfg.IdleShutdownSeconds
		if grace == 0 {
			grace = 30
		} // 運用上の暫定既定値。ゲームルールの確定値ではない。
		provider.power = newVMPowerManager(provider, time.Duration(grace)*time.Second, &virshPower{cfg: _cfg})
	}
	return provider, nil
}

// CheckRoomは管理APIから既存ルームを照会するだけで、VMディスクや中継ポートを割り当てない。
// 管理用Bearerや内部ゲストIPをプレイヤー向け状態へ含めない。
func (_provider *VMProvider) CheckRoom(_ctx context.Context) error {
	file, err := os.Open(_provider.cfg.TokenFile)
	if err != nil {
		return errors.New("legacy API credential is unavailable")
	}
	raw, readErr := io.ReadAll(io.LimitReader(file, 4097))
	file.Close()
	token := strings.TrimSpace(string(raw))
	if readErr != nil || len(raw) > 4096 || len(token) < 32 || strings.ContainsAny(token, "\r\n\t ") {
		return errors.New("invalid legacy API credential")
	}
	req, err := http.NewRequestWithContext(_ctx, http.MethodGet,
		_provider.cfg.LegacyURL+"/rooms/"+_provider.cfg.RoomID, nil)
	if err != nil {
		return errors.New("cannot prepare private room query")
	}
	req.Header.Set("Authorization", "Bearer "+token)
	response, err := _provider.client.Do(req)
	if err != nil {
		return errors.New("private VM manager is unavailable")
	}
	defer response.Body.Close()
	if response.StatusCode != http.StatusOK {
		return errors.New("private VM manager rejected the room query")
	}
	var room struct {
		ID       string `json:"id"`
		VM       string `json:"vm"`
		State    string `json:"state"`
		Port     int    `json:"port"`
		GuestIP  string `json:"guest_ip"`
		Endpoint *struct {
			Host      string `json:"host"`
			Port      int    `json:"port"`
			Transport string `json:"transport"`
		} `json:"endpoint"`
	}
	body, err := io.ReadAll(io.LimitReader(response.Body, 16385))
	if err != nil || len(body) > 16384 || json.Unmarshal(body, &room) != nil {
		return errors.New("invalid private room response")
	}
	// readyという状態だけでなく、VM・内部IP・中継先・UDPポートを固定設定と照合する。
	if room.ID != _provider.cfg.RoomID || room.VM != "hklobby-"+_provider.cfg.RoomID ||
		room.State != "ready" || room.GuestIP != _provider.cfg.GuestHost ||
		room.Port != _provider.cfg.PublicPort || room.Endpoint == nil ||
		room.Endpoint.Host != _provider.cfg.RelayHost || room.Endpoint.Port != _provider.cfg.PublicPort || room.Endpoint.Transport != "udp" {
		return errors.New("configured VM and relay are not ready or have changed")
	}
	return nil
}

// Acquireは管理APIで対象を照合してワーカーを取得する。電源管理が有効ならVM起動と利用権の確保も行う。
func (_provider *VMProvider) Acquire(_ctx context.Context, _spec Spec) (Worker, error) {
	if _provider.power != nil {
		return _provider.power.acquire(_ctx, _spec)
	}
	if _provider.cfg.VMID == "" {
		if err := _provider.CheckRoom(_ctx); err != nil {
			return nil, err
		}
	}
	return _provider.process.Acquire(_ctx, _spec)
}

// acquireWithBootTimeoutはプールの起動期限を電源停止待ちの後に適用する内部経路。
func (_provider *VMProvider) acquireWithBootTimeout(_ctx context.Context, _spec Spec, _bootTimeout time.Duration) (Worker, error) {
	if _provider.power != nil {
		return _provider.power.acquireWithBootTimeout(_ctx, _spec, _bootTimeout)
	}
	ctx, cancel := context.WithTimeout(_ctx, _bootTimeout)
	defer cancel()
	return _provider.Acquire(ctx, _spec)
}

// Releaseは試合のワーカーをRESETする。電源管理時は利用権を返し、アイドル停止までの猶予を開始する。
func (_provider *VMProvider) Release(_ctx context.Context, _worker Worker) error {
	if _provider.power != nil {
		return _provider.power.release(_ctx, _worker)
	}
	err := _provider.process.Release(_ctx, _worker)
	if err == nil && _provider.cfg.VMID != "" {
		return _provider.process.StopIdle(_ctx)
	}
	return err
}

// EventsはSSH先ワーカーの標準出力から解析したイベントを、ローカル起動と同じ形式で返す。
func (_provider *VMProvider) Events() <-chan Event { return _provider.process.Events() }

// Closeは管理APIの待機接続を閉じ、電源管理設定に応じてVM停止処理またはSSHプロセスの終了を行う。
func (_provider *VMProvider) Close() error {
	_provider.client.CloseIdleConnections()
	if _provider.power != nil {
		return _provider.power.close()
	}
	return _provider.process.Close()
}
