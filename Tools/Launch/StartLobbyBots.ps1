# 指定人数のBotをLAN内Ubuntuまたは公開ロビーへ接続します。
[CmdletBinding(SupportsShouldProcess = $true, ConfirmImpact = 'Low')]
param(
    [Parameter(Mandatory = $true, Position = 0)][ValidateRange(1,100)][int]$Bots,
    [ValidateSet('Lan','Remote')][string]$Mode = 'Lan',
    [ValidateRange(1,3600)][int]$DurationSeconds = 120,
    [ValidateRange(1,3600)][int]$PreparationTimeoutSeconds = 120,
    [ValidateRange(1,100)][int]$LobbyConcurrency = 8,
    [string]$LobbyUrl = '',
    [string]$LanServer = '',
    [string]$Output = ''
)

$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($LobbyUrl)) {
    $LobbyUrl = if ($Mode -eq 'Lan') { $env:HK_LAN_LOBBY_URL } else { $env:HK_REMOTE_LOBBY_URL }
    if ([string]::IsNullOrWhiteSpace($LobbyUrl)) { $LobbyUrl = 'tls://203.0.113.22:8081' }
}
$lobbyUri = $null
if ($LobbyUrl -cnotmatch '^tls://[^/?#@\s]+:[0-9]+$' -or
    ![Uri]::TryCreate($LobbyUrl, [UriKind]::Absolute, [ref]$lobbyUri) -or $lobbyUri.Scheme -ne 'tls' -or
    !$lobbyUri.Host -or $lobbyUri.Port -lt 1 -or $lobbyUri.UserInfo -or $lobbyUri.Query -or $lobbyUri.Fragment -or
    $lobbyUri.AbsolutePath -notin @('', '/')) {
    throw 'LobbyUrl must be tls://host:port.'
}

$parameters = @{
    LobbyUrl = $LobbyUrl
    Bots = $Bots
    DurationSeconds = $DurationSeconds
    # 短い実行時間でも、既存ランチャーのwarmupより長いことを保証します。
    WarmupSeconds = [Math]::Min(5, $DurationSeconds - 1)
    PreparationTimeoutSeconds = $PreparationTimeoutSeconds
    LobbyConcurrency = $LobbyConcurrency
    Output = $Output
    Confirm = $false
}
if ($Mode -eq 'Lan') {
    if ([string]::IsNullOrWhiteSpace($LanServer)) {
        $LanServer = if ($env:HK_LAN_SERVER) { $env:HK_LAN_SERVER } else { '127.0.0.1' }
    }
    $lanAddress = $null
    if (![Net.IPAddress]::TryParse($LanServer, [ref]$lanAddress) -or
        $lanAddress.AddressFamily -ne [Net.Sockets.AddressFamily]::InterNetwork) {
        throw 'LanServer must be an IPv4 address without a port.'
    }
    # TLSの照合名と、ロビーが割り当てるUDPポート・認証情報を維持します。
    $parameters.LobbyConnectAddress = '{0}:{1}' -f $lanAddress, $lobbyUri.Port
    $parameters.BattleHost = $lanAddress.ToString()
}

Write-Host "Mode=$Mode Bots=$Bots Duration=${DurationSeconds}s Lobby=$LobbyUrl"
if ($Mode -eq 'Lan') { Write-Host "LAN lobby=$($parameters.LobbyConnectAddress) UDP host=$($parameters.BattleHost)" }
if (!$PSCmdlet.ShouldProcess("$Mode / $LobbyUrl / $Bots bots", 'Start lobby bots')) { return }

$launcher = Join-Path $PSScriptRoot 'StartRemoteLobbyBots.ps1'
& $launcher @parameters
