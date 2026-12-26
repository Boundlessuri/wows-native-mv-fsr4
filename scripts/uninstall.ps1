param([string]$GameBin64 = '')
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
function Find-WoWsBin64 {
    param([string]$Explicit)
    if ($Explicit) { if (Test-Path (Join-Path $Explicit 'WorldOfWarships64.exe')) { return (Resolve-Path $Explicit).Path }; throw "Invalid -GameBin64 path: $Explicit" }
    $steamPaths = @()
    $sp = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
    if ($sp) { $steamPaths += $sp }
    $ip = (Get-ItemProperty 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam' -ErrorAction SilentlyContinue).InstallPath
    if ($ip) { $steamPaths += $ip }
    $libs = @()
    foreach ($s in $steamPaths) {
        if (Test-Path $s) { $libs += $s }
        $vdf = Join-Path $s 'steamapps\libraryfolders.vdf'
        if (Test-Path $vdf) {
            $content = Get-Content $vdf -Raw
            $m = [regex]::Matches($content, '"path"\s+"([^"]+)"')
            foreach ($g in $m) { $val = $g.Groups[1].Value.Replace('\\', '\'); if ($val -match '^[A-Za-z]:\\') { $libs += $val } }
        }
    }
    $cands = @()
    foreach ($lib in ($libs | Select-Object -Unique)) {
        if (-not (Test-Path -LiteralPath $lib -ErrorAction SilentlyContinue)) { continue }
        $binRoot = $lib.TrimEnd('\') + '\steamapps\common\World of Warships\bin'
        if (Test-Path -LiteralPath $binRoot -ErrorAction SilentlyContinue) {
            $dirs = Get-ChildItem $binRoot -Directory | Where-Object { Test-Path (Join-Path $_.FullName 'bin64\WorldOfWarships64.exe') }
            foreach ($d in $dirs) { $cands += (Join-Path $d.FullName 'bin64') }
        }
    }
    $best = $cands | Sort-Object -Descending | Select-Object -First 1
    if (-not $best) { throw 'World of Warships bin64 not auto-found. Pass -GameBin64 "<path>\bin\<ver>\bin64".' }
    return (Resolve-Path $best).Path
}

function Set-IniValues {
    param([string]$Text, [hashtable]$Sections)
    $lines = $Text -replace "`r`n", "`n" -split "`n"
    $out = New-Object System.Collections.Generic.List[string]
    $cur = ''
    $seen = @{}
    foreach ($ln in $lines) {
        $t = $ln.Trim()
        if ($t.StartsWith('[') -and $t.EndsWith(']')) {
            if ($Sections.ContainsKey($cur)) {
                foreach ($k in $Sections[$cur].Keys) {
                    if (-not $seen.ContainsKey("$cur|$k")) { $out.Add("$k = $($Sections[$cur][$k])") }
                }
            }
            $rawSec = $t.Substring(1, $t.Length - 2)
            $cur = ''
            foreach ($sk in $Sections.Keys) { if ($sk -eq $rawSec) { $cur = $sk } }
            $out.Add($ln)
            continue
        }
        if ($Sections.ContainsKey($cur) -and $ln.Contains('=') -and -not $t.StartsWith(';') -and -not $t.StartsWith('#')) {
            $k = $ln.Split('=')[0].Trim()
            if ($Sections[$cur].ContainsKey($k)) {
                $out.Add("$k = $($Sections[$cur][$k])")
                $seen["$cur|$k"] = $true
                continue
            }
        }
        $out.Add($ln)
    }
    if ($Sections.ContainsKey($cur)) {
        foreach ($k in $Sections[$cur].Keys) {
            if (-not $seen.ContainsKey("$cur|$k")) { $out.Add("$k = $($Sections[$cur][$k])") }
        }
    }
    return (($out -join "`r`n") + "`r`n")
}

$bin = Find-WoWsBin64 -Explicit $GameBin64
$lastFile = Join-Path $bin '_native_mv_last_backup.txt'
$dirs = @()
if (Test-Path $lastFile) { $d = (Get-Content $lastFile -Raw).Trim(); if (Test-Path $d) { $dirs += $d } }
$more = Get-ChildItem $bin -Directory -Filter '_native_mv_backup_*' | Sort-Object Name -Descending
foreach ($m in $more) { $dirs += $m.FullName }
$restore = $dirs | Select-Object -Unique | Select-Object -First 1
if ($restore -and (Test-Path $restore)) {
    $items = Get-ChildItem $restore -Recurse -File
    foreach ($it in $items) {
        $rel = $it.FullName.Substring($restore.Length).TrimStart('\')
        Copy-Item -LiteralPath $it.FullName -Destination (Join-Path $bin $rel) -Force
    }
    Write-Host "Restored original files from $restore"
} else {
    Write-Host 'No backup folder found.'
}
foreach ($rel in @('aaa_native_mv.addon64', 'OptiScaler\plugins\AsiMvSource.asi')) {
    $p = Join-Path $bin $rel
    if (Test-Path $p) { Remove-Item -LiteralPath $p -Force }
}
Write-Host 'Uninstall complete.'