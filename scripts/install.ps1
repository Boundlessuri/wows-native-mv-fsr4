param([string]$GameBin64 = '', [string]$OptiScalerDll = '', [switch]$CleanPlugins)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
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
    $res = ($out -join "`r`n")
    foreach ($sk in $Sections.Keys) {
        $foundSec = $false
        foreach ($ln in $out) { if ($ln.Trim() -eq ("[" + $sk + "]")) { $foundSec = $true; break } }
        if (-not $foundSec) {
            $res += "`r`n[" + $sk + "]`r`n"
            foreach ($k in $Sections[$sk].Keys) { $res += ($k + " = " + $Sections[$sk][$k] + "`r`n") }
        }
    }
    return ($res + "`r`n")
}

$bin = Find-WoWsBin64 -Explicit $GameBin64
Write-Host "Target bin64: $bin"
$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$bak = Join-Path $bin ("_taa_bridge_backup_" + $stamp)
New-Item -ItemType Directory -Force -Path $bak | Out-Null

function Backup-IfExists([string]$p) {
    if (Test-Path -LiteralPath $p) {
        $rel = $p.Substring($bin.Length).TrimStart('\')
        $dest = Join-Path $bak $rel
        New-Item -ItemType Directory -Force -Path (Split-Path $dest -Parent) | Out-Null
        Copy-Item -LiteralPath $p -Destination $dest -Force
    }
}

$dxgi = Join-Path $bin 'dxgi.dll'
if ($OptiScalerDll) { Backup-IfExists $dxgi; Copy-Item -LiteralPath $OptiScalerDll -Destination $dxgi -Force }
elseif (-not (Test-Path -LiteralPath $dxgi)) { throw 'dxgi.dll not found. Pass -OptiScalerDll pointing to OptiScaler.dll (OptiScaler placed as dxgi.dll).' }
else { Write-Host 'Using existing bin64\dxgi.dll (assumed OptiScaler).' }

$pluginsDir = Join-Path $bin 'OptiScaler\plugins'
New-Item -ItemType Directory -Force -Path $pluginsDir | Out-Null
if ($CleanPlugins) { Remove-Item -Path (Join-Path $pluginsDir '*.asi') -Force -ErrorAction SilentlyContinue }
$otherAsi = Get-ChildItem -LiteralPath $pluginsDir -Filter '*.asi' -File -ErrorAction SilentlyContinue | Where-Object { $_.Name -ne 'TaaFsrBridge.asi' }
foreach ($f in $otherAsi) { Write-Warning "Other .asi plugin present (could hook same functions): $($f.Name)" }

$asiSrc = Join-Path $repo 'build\TaaFsrBridge.asi'
if (-not (Test-Path -LiteralPath $asiSrc)) { throw 'Missing build\TaaFsrBridge.asi. Run scripts\build.ps1 first.' }
$asiDst = Join-Path $pluginsDir 'TaaFsrBridge.asi'
Backup-IfExists $asiDst
Copy-Item -LiteralPath $asiSrc -Destination $asiDst -Force

$upIniPath = Join-Path $bin 'upscale_bridge.ini'
Backup-IfExists $upIniPath
Copy-Item -LiteralPath (Join-Path $repo 'config\upscale_bridge.ini.example') -Destination $upIniPath -Force
$optIniPath = Join-Path $bin 'OptiScaler.ini'
Backup-IfExists $optIniPath
$baseIni = if (Test-Path -LiteralPath $optIniPath) { Get-Content $optIniPath -Raw -Encoding UTF8 } else { Get-Content (Join-Path $repo 'config\OptiScaler.ini.example') -Raw -Encoding UTF8 }
$sec = @{
    Upscalers = @{ Dx12Upscaler = 'ffx' }
    FSR = @{ UpscalerIndex = '0'; Fsr4GpuSupport = '2'; Fsr4Model = '1'; Fsr4Preset = '0'; Fsr4EnableWatermark = 'true'; FsrNonLinearSRGB = 'true' }
    Plugins = @{ LoadReShade = 'false'; LoadAsiPlugins = 'true' }
    Menu = @{ OverlayMenu = 'true'; ShortcutKey = '45' }
    InitFlags = @{ DisplayResolution = 'false' }
    Sharpness = @{ OverrideSharpness = 'true'; Sharpness = '0.25' }
    ProcessFilter = @{ TargetProcessName = 'WorldOfWarships64.exe' }
}
[System.IO.File]::WriteAllText($optIniPath, (Set-IniValues -Text $baseIni -Sections $sec), (New-Object System.Text.UTF8Encoding($false)))
Set-Content -Path (Join-Path $bin '_taa_bridge_last_backup.txt') -Value $bak -Encoding ASCII
Write-Host 'Install complete. IMPORTANT: Keep in-game anti-aliasing on WG TSS (aaMode=HIGH), NOT classic TAA or FXAA.'
Write-Host 'Start the game from Steam. Press Insert for OptiScaler menu.'
