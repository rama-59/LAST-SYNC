# Copied launcher + stub connector: no SSH, GUI or server is started.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$run = Join-Path $root ('Artifacts/GoBattle/measurements/launcher-tests-' + [Guid]::NewGuid().ToString('N'))
$fixture = Join-Path $run 'fixture with spaces'
foreach ($dir in @('Launchers','GoBattle','Tools/Controller')) { $null = New-Item -ItemType Directory -Path (Join-Path $fixture $dir) -Force }
@'
@echo off
setlocal
rem Remote management is the default. Use -Help for arguments, -Local for local tests.
powershell.exe -NoProfile -File "%~dp0..\GoBattle\ControllerLauncher.ps1" %*
exit /b %errorlevel%
'@ | Set-Content -LiteralPath (Join-Path $fixture 'Launchers/StartGoBattleController.bat') -Encoding ASCII
Copy-Item -LiteralPath (Join-Path $root 'GoBattle/ControllerLauncher.ps1') -Destination (Join-Path $fixture 'GoBattle')
@'
param($SshHost,$IdentityFile,$KnownHostsFile,$LocalPort,$RemotePort,$Controller="DEFAULT_GUI")
if ($SshHost -eq 'fail@host') { throw 'STUB_CONNECT_FAILURE' }
Write-Output "STUB: host=$SshHost identity=$IdentityFile known=$KnownHostsFile local=$LocalPort remote=$RemotePort target=$env:HK_CONTROLLER_REMOTE_TARGET controller=$Controller"
'@ | Set-Content -LiteralPath (Join-Path $fixture 'Tools/Controller/ConnectGoBattleController.ps1') -Encoding UTF8
$bat = Join-Path $fixture 'Launchers/StartGoBattleController.bat'
$count = 0
function Test-Launch([string]$Name,[string]$Arguments,[int]$ExpectedExit,[string]$ExpectedText,[switch]$Direct) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.WindowStyle = 'Hidden'
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    if ($Direct) {
        $info.FileName = 'powershell.exe'
        $info.Arguments = '-NoProfile -NonInteractive -File "' + (Join-Path $fixture 'GoBattle/ControllerLauncher.ps1') + '" ' + $Arguments
    } else {
        $info.FileName = 'cmd.exe'
        $info.Arguments = '/d /s /c ""' + $bat + '" ' + $Arguments + '"'
    }
    $p = [Diagnostics.Process]::Start($info)
    $stdout = $p.StandardOutput.ReadToEnd()
    $stderr = $p.StandardError.ReadToEnd()
    $p.WaitForExit()
    $code = $p.ExitCode
    $p.Dispose()
    $output = $stdout + $stderr
    $output | Set-Content -LiteralPath (Join-Path $run ($Name + '.log')) -Encoding UTF8
    if ($code -ne $ExpectedExit -or $output -notmatch $ExpectedText) { throw "$Name failed: exit=$code expected=$ExpectedExit`n$output" }
    if ($ExpectedText -notmatch 'STUB' -and $output -match 'STUB:') { throw "$Name unexpectedly invoked connector" }
    $script:count++
    Write-Host "PASS $Name"
}
$remote = '-SshHost user@host -IdentityFile "C:\key folder\identity" -KnownHostsFile "C:\host folder\known_hosts"'
Test-Launch help '-Help' 0 'Remote Ubuntu management'
Test-Launch no_args '' 1 'Remote is the default'
Test-Launch remote_default $remote 0 'STUB:.*local=42816 remote=42816'
Test-Launch quoted_paths $remote 0 'STUB:.*identity=C:\\key folder\\identity known=C:\\host folder\\known_hosts'
Test-Launch custom_ports ($remote + ' -LocalPort 42817 -RemotePort 42818') 0 'STUB:.*local=42817 remote=42818'
Test-Launch remote_metadata $remote 0 'STUB:.*target=user@host:42816'
Test-Launch default_gui $remote 0 'STUB:.*controller=DEFAULT_GUI'
Test-Launch custom_gui ($remote + ' -Controller "C:\build folder\GoBattleController.exe"') 0 'STUB:.*controller=C:\\build folder\\GoBattleController.exe'
Test-Launch local_gui_rejected '-Local -Controller custom.exe -DryRun' 1 'for remote management only'
Test-Launch explicit_remote ($remote + ' -Remote') 0 'STUB:'
Test-Launch direct_remote $remote 0 'STUB:.*remote=42816' -Direct
Test-Launch remote_plan ($remote + ' -DryRun') 0 'Remote launch plan:.*42816'
Test-Launch local_plan '-Local -DryRun -Mode Lobby -Players 2 -ClientCount 1' 0 'Local test launch plan: Mode=Lobby Players=2 ClientCount=1'
Test-Launch reject_implicit_local '-Mode Standalone' 1 'for local tests only'
Test-Launch reject_old_port ($remote + ' -AdminPort 42816') 1 'for local tests only'
Test-Launch reject_remote_check ($remote + ' -CheckOnly') 1 'for local tests only'
Test-Launch reject_mixed ($remote + ' -Local') 1 'for remote management only'
Test-Launch reject_switches '-Local -Remote' 1 'not both'
Test-Launch reject_bad_host '-SshHost bad -IdentityFile key -KnownHostsFile hosts' 1 'must be user@host'
Test-Launch reject_bad_port ($remote + ' -RemotePort 0') 1 'RemotePort'
Test-Launch connector_failure ($remote.Replace('user@host','fail@host')) 1 'STUB_CONNECT_FAILURE'
Write-Host "PASS $count launcher routing tests. Logs: $run"

$originalTarget = $env:HK_CONTROLLER_REMOTE_TARGET
try {
    $env:HK_CONTROLLER_REMOTE_TARGET = 'previous@host:12345'
    $script = Join-Path $fixture 'GoBattle/ControllerLauncher.ps1'
    $null = & $script -SshHost user@host -IdentityFile key -KnownHostsFile hosts
    if ($env:HK_CONTROLLER_REMOTE_TARGET -ne 'previous@host:12345') { throw 'Metadata not restored after success.' }
    try { $null = & $script -SshHost fail@host -IdentityFile key -KnownHostsFile hosts; throw 'Expected failure absent.' }
    catch { if ($_ -notmatch 'STUB_CONNECT_FAILURE') { throw } }
    if ($env:HK_CONTROLLER_REMOTE_TARGET -ne 'previous@host:12345') { throw 'Metadata not restored after failure.' }
    Write-Host 'PASS remote metadata restored after success and failure'
}
finally { $env:HK_CONTROLLER_REMOTE_TARGET = $originalTarget }
