param(
    [string]$GameBin64 = '',
    [string]$OptiScalerDll = '',
    [string]$ReShadeDll = '',
    [switch]$ForceConfig
)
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
Write-Host "Target bin64: $bin"
$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$bak = Join-Path $bin ("_native_mv_backup_" + $stamp)
New-Item -ItemType Directory -Force -Path $bak | Out-Null

function Backup-IfExists([string]$p) {
    if (Test-Path $p) {
        $rel = $p.Substring($bin.Length).TrimStart('\')
        $dest = Join-Path $bak $rel
        New-Item -ItemType Directory -Force -Path (Split-Path $dest -Parent) | Out-Null
        Copy-Item -LiteralPath $p -Destination $dest -Force
    }
}

$dxgi = Join-Path $bin 'dxgi.dll'
Backup-IfExists $dxgi
if ($OptiScalerDll) { Copy-Item -LiteralPath $OptiScalerDll -Destination $dxgi -Force }
elseif (-not (Test-Path $dxgi)) { throw "dxgi.dll missing in game bin64. Pass -OptiScalerDll '<path>\OptiScaler.dll'." }
else { Write-Host 'Keeping existing bin64\dxgi.dll.' }

$rsDst = Join-Path $bin 'ReShade64.dll'
if ($ReShadeDll) { Copy-Item -LiteralPath $ReShadeDll -Destination $rsDst -Force }
elseif (-not (Test-Path $rsDst)) { throw 'ReShade64.dll not found. Pass -ReShadeDll "<path>\ReShade64.dll".' }

New-Item -ItemType Directory -Force -Path (Join-Path $bin 'OptiScaler\plugins'), (Join-Path $bin 'reshade-shaders\Shaders') | Out-Null
$pairs = @(
    @((Join-Path $repo 'build\AsiMvSource.asi'), (Join-Path $bin 'OptiScaler\plugins\AsiMvSource.asi')),
    @((Join-Path $repo 'build\aaa_native_mv.addon64'), (Join-Path $bin 'aaa_native_mv.addon64')),
    @((Join-Path $repo 'src\shader\DLSS5_Feed.fx'), (Join-Path $bin 'reshade-shaders\Shaders\DLSS5_Feed.fx'))
)
foreach ($pr in $pairs) {
    if (-not (Test-Path $pr[0])) { throw "Missing build file $($pr[0]) - run build.ps1 first." }
    Backup-IfExists $pr[1]
    Copy-Item -LiteralPath $pr[0] -Destination $pr[1] -Force
}

$optIniPath = Join-Path $bin 'OptiScaler.ini'
Backup-IfExists $optIniPath
$baseIni = if (Test-Path $optIniPath) { Get-Content $optIniPath -Raw } else { Get-Content (Join-Path $repo 'config\OptiScaler.ini.example') -Raw }
$sec = @{
    Upscalers = @{ Dx12Upscaler = 'ffx' }
    FSR = @{ UpscalerIndex = '0'; Fsr4GpuSupport = '4'; Fsr4Model = '3'; Fsr4Preset = '0'; Fsr4EnableWatermark = 'true' }
    Plugins = @{ LoadReShade = 'true'; LoadAsiPlugins = 'true' }
    Menu = @{ OverlayMenu = 'true'; ShortcutKey = '45' }
    ProcessFilter = @{ TargetProcessName = 'WorldOfWarships64.exe' }
}
[System.IO.File]::WriteAllText($optIniPath, (Set-IniValues -Text $baseIni -Sections $sec), [System.Text.Encoding]::ASCII)

$rsSrc = Join-Path $repo 'config\ReShade.ini.example'
$q = Get-Content $rsSrc -Raw
$q = [regex]::Replace($q, '(?m)^EffectSearchPaths=.*$', { param($m) 'EffectSearchPaths=' + $bin + '\reshade-shaders\Shaders\**' })
$q = [regex]::Replace($q, '(?m)^PresetPath=.*$', { param($m) 'PresetPath=' + $bin + '\ReShadePreset.ini' })
$q = [regex]::Replace($q, '(?m)^StartupPresetPath=.*$', { param($m) 'StartupPresetPath=' + $bin + '\ReShadePreset.ini' })
$q = [regex]::Replace($q, '(?m)^NoEffectCache=.*$', { param($m) 'NoEffectCache=0' })
Backup-IfExists (Join-Path $bin 'ReShade.ini')
[System.IO.File]::WriteAllText((Join-Path $bin 'ReShade.ini'), $q, [System.Text.Encoding]::ASCII)

$copyItems = @(
    @{ src = 'config\ReShadePreset.ini'; dst = 'ReShadePreset.ini'; force = $true }
    @{ src = 'config\dlss5-feed.cfg.example'; dst = 'dlss5-feed.cfg'; force = $false }
    @{ src = 'config\native_feed.ini'; dst = 'native_feed.ini'; force = $false }
)
foreach ($ci in $copyItems) {
    $src = Join-Path $repo $ci.src
    $dst = Join-Path $bin $ci.dst
    if ((Test-Path $dst) -and (-not $ForceConfig) -and (-not $ci.force)) {
        Write-Host "Keeping existing $($ci.dst) (pass -ForceConfig to replace)."
    } else {
        Backup-IfExists $dst
        Copy-Item -LiteralPath $src -Destination $dst -Force
    }
}
Set-Content -Path (Join-Path $bin '_native_mv_last_backup.txt') -Value $bak -Encoding ASCII
Write-Host 'Install complete. Start the game normally from Steam.'
Write-Host 'OptiScaler panel: Insert | ReShade panel: Home'