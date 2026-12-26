param(
    [string]$BuildDir = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build')
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vcDir = $null
if (Test-Path $vswhere) {
    $inst = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($inst) {
        $inst = @($inst)[0]
        $msvcRoot = Join-Path $inst 'VC\Tools\MSVC'
        $ver = Get-ChildItem $msvcRoot -Directory | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
        if ($ver) { $vcDir = $ver.FullName }
    }
}
if (-not $vcDir) {
    $fallback = 'C:\Program Files\Microsoft Visual Studio'
    if (Test-Path $fallback) {
        $cands = Get-ChildItem $fallback -Recurse -Directory -ErrorAction SilentlyContinue | Where-Object { $_.FullName -match '\\VC\\Tools\\MSVC\\[^\\]+$' }
        $best = $cands | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
        if ($best) { $vcDir = $best.FullName }
    }
}
if (-not $vcDir) { throw 'MSVC toolchain not found. Install Visual Studio with Desktop C++ workload.' }

$sdkRoot = 'C:\Program Files (x86)\Windows Kits\10'
$sdkVer = (Get-ChildItem (Join-Path $sdkRoot 'Include') -Directory | Sort-Object Name -Descending | Select-Object -First 1).Name
$env:INCLUDE = "$vcDir\include;$sdkRoot\Include\$sdkVer\ucrt;$sdkRoot\Include\$sdkVer\shared;$sdkRoot\Include\$sdkVer\um"
$env:LIB = "$vcDir\lib\x64;$sdkRoot\Lib\$sdkVer\ucrt\x64;$sdkRoot\Lib\$sdkVer\um\x64"
$env:PATH = "$vcDir\bin\Hostx64\x64;$sdkRoot\bin\$sdkVer\x64;$env:PATH"

$inc = Join-Path $repo 'third_party\reshade'
Push-Location $BuildDir
try {
    & cl.exe /nologo /LD /EHsc /std:c++17 /O2 /MT /guard:cf (Join-Path $repo 'src\AsiMvSource.cpp') /Fo:AsiMvSource.obj /link /guard:cf /OUT:AsiMvSource.asi
    if ($LASTEXITCODE -ne 0) { throw 'AsiMvSource build failed' }
    & cl.exe /nologo /LD /EHsc /std:c++17 /O2 /MT /guard:cf "/I$inc" (Join-Path $repo 'src\NativeMvFeeder.cpp') /Fo:NativeMvFeeder.obj /link /guard:cf /OUT:aaa_native_mv.addon64
    if ($LASTEXITCODE -ne 0) { throw 'NativeMvFeeder build failed' }
} finally { Pop-Location }
Write-Host "Build OK: $BuildDir\AsiMvSource.asi and $BuildDir\aaa_native_mv.addon64"