param([string]$GameBin64 = '')
$ErrorActionPreference = 'Stop'
function Find-WoWsBin64 {
    param([string]$Explicit)
    if ($Explicit) { if (Test-Path -LiteralPath (Join-Path $Explicit 'WorldOfWarships64.exe')) { return (Resolve-Path $Explicit).Path }; throw "Invalid -GameBin64: $Explicit" }
    $steamPaths = @()
    $sp = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
    if ($sp) { $steamPaths += $sp }
    $ip = (Get-ItemProperty 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam' -ErrorAction SilentlyContinue).InstallPath
    if ($ip) { $steamPaths += $ip }
    $libs = @()
    foreach ($s in $steamPaths) {
        if (-not $s) { continue }
        if (Test-Path -LiteralPath $s -ErrorAction SilentlyContinue) { $libs += $s }
        $vdf = Join-Path $s 'steamapps\libraryfolders.vdf'
        if (Test-Path -LiteralPath $vdf -ErrorAction SilentlyContinue) {
            $content = Get-Content $vdf -Raw
            $m = [regex]::Matches($content, '"path"\s+"([^"]+)"')
            foreach ($g in $m) {
                $val = $g.Groups[1].Value.Replace('\\', '\')
                if ($val -match '^[A-Za-z]:\\') { $libs += $val }
            }
        }
    }
    $cands = @()
    foreach ($lib in ($libs | Select-Object -Unique)) {
        if (-not (Test-Path -LiteralPath $lib -ErrorAction SilentlyContinue)) { continue }
        $binRoot = $lib.TrimEnd('\') + '\steamapps\common\World of Warships\bin'
        if (Test-Path -LiteralPath $binRoot -ErrorAction SilentlyContinue) {
            $dirs = Get-ChildItem -LiteralPath $binRoot -Directory -ErrorAction SilentlyContinue
            foreach ($d in $dirs) {
                $b64 = Join-Path $d.FullName 'bin64'
                if (Test-Path -LiteralPath (Join-Path $b64 'WorldOfWarships64.exe') -ErrorAction SilentlyContinue) { $cands += $b64 }
            }
        }
    }
    $best = $cands | Sort-Object -Descending | Select-Object -First 1
    if (-not $best) { throw 'World of Warships bin64 not auto-found. Pass -GameBin64 explicitly.' }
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
$lastFile = Join-Path $bin '_taa_bridge_last_backup.txt'
$dirs = @()
if (Test-Path -LiteralPath $lastFile) { $d = (Get-Content $lastFile -Raw).Trim(); if (Test-Path -LiteralPath $d) { $dirs += $d } }
$more = Get-ChildItem -LiteralPath $bin -Directory -Filter '_taa_bridge_backup_*' -ErrorAction SilentlyContinue | Sort-Object Name -Descending
foreach ($m in $more) { $dirs += $m.FullName }
$restore = $dirs | Select-Object -Unique | Select-Object -First 1
if ($restore -and (Test-Path -LiteralPath $restore)) {
    $items = Get-ChildItem -LiteralPath $restore -Recurse -File
    foreach ($it in $items) {
        $rel = $it.FullName.Substring($restore.Length).TrimStart('\')
        Copy-Item -LiteralPath $it.FullName -Destination (Join-Path $bin $rel) -Force
    }
    Write-Host "Restored backed-up files from $restore"
}
$lastRestoreCheck = $false
if ($restore -and (Test-Path -LiteralPath (Join-Path $restore 'upscale_bridge.ini'))) { $lastRestoreCheck = $true }
if (-not $lastRestoreCheck) { $ui = Join-Path $bin 'upscale_bridge.ini'; if (Test-Path -LiteralPath $ui) { Remove-Item -LiteralPath $ui -Force } }
$asi = Join-Path $bin 'OptiScaler\plugins\TaaFsrBridge.asi'
if (Test-Path -LiteralPath $asi) { Remove-Item -LiteralPath $asi -Force }
Write-Host 'Uninstall complete (TaaFsrBridge.asi removed; backed up OptiScaler.ini/dxgi.dll restored).' 
