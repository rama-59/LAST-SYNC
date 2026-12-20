# 測定中のCPU周波数・性能比・使用率・温度(ACPI熱ゾーン)を1秒ごとにCSVへ記録する。
# 使い方: powershell -File cpu_telemetry.ps1 -Output <csv> -Seconds <秒>
param([Parameter(Mandatory)][string]$Output, [int]$Seconds = 1200)
$counters = @(
    '\Processor Information(_Total)\% Processor Performance',
    '\Processor Information(_Total)\Processor Frequency',
    '\Processor Information(_Total)\% Processor Utility',
    '\Thermal Zone Information(*)\Temperature')
"utc,perf_pct,freq_mhz,utility_pct,thermal_c" | Out-File $Output -Encoding utf8
$end = (Get-Date).AddSeconds($Seconds)
while ((Get-Date) -lt $end) {
    $s = (Get-Counter $counters -ErrorAction SilentlyContinue).CounterSamples
    $v = @{}
    foreach ($x in $s) {
        if ($x.Path -like '*% processor performance') { $v.perf = $x.CookedValue }
        elseif ($x.Path -like '*processor frequency') { $v.freq = $x.CookedValue }
        elseif ($x.Path -like '*% processor utility') { $v.util = $x.CookedValue }
        elseif ($x.Path -like '*temperature') { $v.temp = $x.CookedValue - 273.15 }
    }
    "{0},{1:F1},{2:F0},{3:F1},{4:F1}" -f (Get-Date).ToUniversalTime().ToString('o'), $v.perf, $v.freq, $v.util, $v.temp |
        Out-File $Output -Append -Encoding utf8
}
