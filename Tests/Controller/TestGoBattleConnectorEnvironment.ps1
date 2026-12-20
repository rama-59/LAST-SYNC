# Execute only the connector's child-launch helper with a harmless local probe.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$run = Join-Path $root ('Artifacts/GoBattle/measurements/connector-env-' + [Guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $run
$probe = Join-Path $run 'probe.ps1'
@'
param($Output)
@{ endpoint=$env:HK_BATTLE_ADMIN_ENDPOINT; authority=$env:HK_BATTLE_ADMIN_HTTP_HOST; target=$env:HK_CONTROLLER_REMOTE_TARGET; hasToken=!!$env:HK_BATTLE_ADMIN_TOKEN; hasLobbyToken=!!$env:HK_LOBBY_ADMIN_TOKEN } | ConvertTo-Json | Set-Content -LiteralPath $Output
'@ | Set-Content -LiteralPath $probe -Encoding UTF8
$tokens = $null; $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile((Join-Path $root 'Tools/Controller/ConnectGoBattleController.ps1'),[ref]$tokens,[ref]$errors)
if ($errors.Count) { throw 'Connector parse error' }
$function = $ast.Find({ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Start-Owned' }, $true)
Invoke-Expression $function.Extent.Text
$SshHost = 'synthetic@host'; $LocalPort = 64665; $RemotePort = 42816
$token = 'a' * 64
foreach ($admin in @($true,$false)) {
    $output = Join-Path $run ("child-$admin.json")
    $p = Start-Owned (Get-Command powershell.exe).Source @('-NoProfile','-File',$probe,$output) $admin
    if (-not $p.WaitForExit(10000)) { throw 'Probe timeout' }
    if ($p.ExitCode -ne 0) { throw 'Probe failed' }
    $p.Dispose()
    $data = Get-Content -LiteralPath $output -Raw | ConvertFrom-Json
    if ($admin) {
        if ($data.endpoint -ne '127.0.0.1:64665' -or $data.authority -ne '127.0.0.1:42816' -or $data.target -ne 'synthetic@host:42816' -or !$data.hasToken) { throw 'GUI environment mismatch' }
    } elseif ($data.endpoint -or $data.authority -or $data.target -or $data.hasToken) { throw 'SSH child inherited admin environment' }
    if ($data.hasLobbyToken) { throw 'Child inherited host credential' }
}
Write-Host 'PASS connector child environment: local transport, remote authority, display metadata, credential isolation'
