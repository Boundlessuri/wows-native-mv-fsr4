param([string]$BuildDir = '')
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
if (-not $BuildDir) { $BuildDir = Join-Path $repo 'build' }
New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vcDir = $null
if (Test-Path -LiteralPath $vswhere) {
    $inst = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($inst) {
        $instOne = @($inst)[0]
        $msvcRoot = Join-Path $instOne 'VC\Tools\MSVC'
        if (Test-Path -LiteralPath $msvcRoot) {
            $ver = Get-ChildItem $msvcRoot -Directory | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
            if ($ver) { $vcDir = $ver.FullName }
        }
    }
}
if (-not $vcDir) {
    $fallback = 'C:\Program Files\Microsoft Visual Studio'
    if (Test-Path -LiteralPath $fallback) {
        $cands = Get-ChildItem $fallback -Recurse -Directory -ErrorAction SilentlyContinue | Where-Object { $_.FullName -match '\\VC\\Tools\\MSVC\\[^\\]+$' }
        $best = $cands | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
        if ($best) { $vcDir = $best.FullName }
    }
}
if (-not $vcDir) { throw 'MSVC toolchain not found. Install Visual Studio with Desktop C++ workload.' }

$sdkRoot = 'C:\Program Files (x86)\Windows Kits\10'
$sdkVer = (Get-ChildItem (Join-Path $sdkRoot 'Include') -Directory | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1).Name
$env:INCLUDE = "$vcDir\include;$sdkRoot\Include\$sdkVer\ucrt;$sdkRoot\Include\$sdkVer\shared;$sdkRoot\Include\$sdkVer\um"
$env:LIB = "$vcDir\lib\x64;$sdkRoot\Lib\$sdkVer\ucrt\x64;$sdkRoot\Lib\$sdkVer\um\x64"
$env:PATH = "$vcDir\bin\Hostx64\x64;$sdkRoot\bin\$sdkVer\x64;$env:PATH"

Push-Location $BuildDir
try {
    & cl.exe /nologo /LD /EHsc /std:c++17 /O2 /MT /guard:cf (Join-Path $repo 'src\taa_bridge.cpp') (Join-Path $repo 'src\asi_main.cpp') /link /guard:cf /OUT:TaaFsrBridge.asi
    if ($LASTEXITCODE -ne 0) { throw 'TaaFsrBridge.asi build failed' }
} finally { Pop-Location }
Write-Host "Build OK: $BuildDir\TaaFsrBridge.asi"
