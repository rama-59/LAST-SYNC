param()

$ErrorActionPreference = 'Stop'
$repoRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$allowed = @{
    HKengine = @()
    HKGameShared = @('HKengine')
    HKClientRuntime = @('HKengine', 'HKGameShared')
    HKClient = @('HKengine', 'HKGameShared', 'HKClientRuntime')
    HKGame = @('HKengine', 'HKGameShared', 'HKClientRuntime')
}
$errors = [System.Collections.Generic.List[string]]::new()
$compileOwners = @{}
$sourceCount = 0

# ソリューションの各プロジェクトが許可された下位層だけを参照するか確認します。
[xml]$solution = Get-Content -LiteralPath (Join-Path $repoRoot 'HKFrameWorkV2.slnx')
$solutionProjects = @($solution.Solution.Project | ForEach-Object { $_.Path.Replace('\', '/') })
foreach ($module in $allowed.Keys) {
    $projectRelative = "$module/$module.vcxproj"
    if ($projectRelative -notin $solutionProjects) {
        $errors.Add("Solution is missing $projectRelative")
        continue
    }
    $moduleRoot = Join-Path $repoRoot $module
    $projectPath = Join-Path $repoRoot $projectRelative
    [xml]$project = Get-Content -LiteralPath $projectPath
    $references = @($project.SelectNodes("//*[local-name()='ProjectReference']"))
    foreach ($reference in $references) {
        $referencedPath = [System.IO.Path]::GetFullPath((Join-Path $moduleRoot $reference.Include))
        $referencedModule = [System.IO.Path]::GetFileNameWithoutExtension($referencedPath)
        if ($referencedModule -notin $allowed[$module]) {
            $errors.Add("Forbidden project reference: $module -> $referencedModule")
        }
    }

    # 登録済みソースの存在と、引用includeの層の向きを調べます。
    $items = @($project.SelectNodes("//*[local-name()='ItemGroup']/*[local-name()='ClCompile' or local-name()='ClInclude']"))
    foreach ($item in $items) {
        # パス指定のない設定項目は、ソースファイルとして数えません。
        if (!$item.Include) {
            continue
        }
        $source = [System.IO.Path]::GetFullPath((Join-Path $moduleRoot $item.Include))
        if (!(Test-Path -LiteralPath $source -PathType Leaf)) {
            $errors.Add("Missing source in ${module}: $($item.Include)")
            continue
        }
        if ($item.LocalName -eq 'ClCompile') {
            if (!$compileOwners.ContainsKey($source)) {
                $compileOwners[$source] = [System.Collections.Generic.List[string]]::new()
            }
            $compileOwners[$source].Add($module)
        }
        # 外部ライブラリの内部依存は、自作モジュールの境界検査から除きます。
        if ($source -match '[\\/]99-ThirdParty[\\/]') {
            continue
        }
        $sourceCount++
        $sourceText = [System.IO.File]::ReadAllText($source)
        foreach ($match in [regex]::Matches($sourceText, '(?m)^\s*#\s*include\s*"([^"]+)"')) {
            $include = $match.Groups[1].Value
            $candidates = @(
                (Join-Path (Split-Path -Parent $source) $include),
                (Join-Path $repoRoot $include),
                (Join-Path (Join-Path $repoRoot 'HKengine') $include)
            )
            $resolved = $null
            foreach ($candidate in $candidates) {
                if (Test-Path -LiteralPath $candidate -PathType Leaf) {
                    $resolved = [System.IO.Path]::GetFullPath($candidate)
                    break
                }
            }
            if (!$resolved) {
                # imgui等の外部ヘッダ探索はコンパイラが検証します。
                if ($include -match '^(HKGameShared|HKClientRuntime|HKServer|0[1-9]-|1[0-4]-)') {
                    $errors.Add("Unresolved project include: $source -> $include")
                }
                continue
            }
            $relative = [System.IO.Path]::GetRelativePath($repoRoot, $resolved)
            $targetModule = ($relative -split '[\\/]')[0]
            $allowedIncludes = @($module) + $allowed[$module]
            if ($allowed.ContainsKey($targetModule) -and $targetModule -notin $allowedIncludes) {
                $errors.Add("Forbidden source dependency: $module -> $targetModule ($include)")
            }
        }
    }
}

# 各モジュールの実装が漏れなく、所属プロジェクトで一度だけコンパイルされるか確認します。
foreach ($module in @('HKGameShared', 'HKClientRuntime')) {
    foreach ($source in Get-ChildItem -LiteralPath (Join-Path $repoRoot $module) -Filter '*.cpp' -Recurse -File) {
        if ($source.FullName -match '[\\/](x64|Debug|Release)[\\/]') {
            continue
        }
        $testOnly = @('LobbyClientTests.cpp','TcpLobbyClientTests.cpp','TlsInteropTests.cpp','TlsInteropTrust.cpp','TlsLobbyStreamTests.cpp')
        if ($source.DirectoryName -eq (Join-Path $repoRoot 'HKClientRuntime/Network/Lobby') -and $source.Name -in $testOnly) {
            continue # Registered by the adjacent dedicated *Tests.vcxproj, not the runtime library.
        }
        $owners = $compileOwners[$source.FullName]
        if ($null -eq $owners -or $owners.Count -ne 1 -or $owners[0] -ne $module) {
            $errors.Add("Incorrect compile ownership: $($source.FullName) [$($owners -join ', ')]")
        }
    }
}

if ($errors.Count -gt 0) {
    $errors | ForEach-Object { Write-Host "[FAIL] $_" }
    throw "Module boundary check failed: $($errors.Count) issue(s)."
}
Write-Host "[PASS] Module boundaries: $($allowed.Count) projects, $sourceCount source/header registrations checked."
