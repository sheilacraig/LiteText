param(
    [string]$Config = "Release",
    [string]$OutSubDir = "",
    [switch]$Clean,
    [switch]$SkipDeploy,
    [switch]$RunTests,
    [switch]$RunBench
)

$ErrorActionPreference = "Stop"
$Root = $PSScriptRoot
$Sub = if ([string]::IsNullOrWhiteSpace($OutSubDir)) { $Config } else { $OutSubDir }
$BuildDir = Join-Path $Root "build\$Sub"
$QtDir = Join-Path $Root "third_party\qt\6.8.3\msvc2022_64"
$Vcvars = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
$Ninja = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"

if (-not (Test-Path $Vcvars)) { throw "vcvars64.bat not found at $Vcvars" }
if (-not (Test-Path $QtDir))  { throw "Qt 6.8.3 not found at $QtDir" }

if ($Clean -and (Test-Path $BuildDir)) {
    Remove-Item -Recurse -Force $BuildDir
}
New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null

$batPath = Join-Path $BuildDir "_run_build.cmd"
@"
@echo off
chcp 65001 > nul
set VSLANG=1033
call "$Vcvars"
if errorlevel 1 exit /b 1
cmake -S "$Root" -B "$BuildDir" -G Ninja -DCMAKE_MAKE_PROGRAM="$Ninja" -DCMAKE_BUILD_TYPE=$Config -DCMAKE_PREFIX_PATH="$QtDir"
if errorlevel 1 exit /b 1
cmake --build "$BuildDir" --parallel
if errorlevel 1 exit /b 1
"@ | Set-Content -Path $batPath -Encoding ASCII

cmd.exe /c "`"$batPath`""
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if (-not $SkipDeploy) {
    $Windeployqt = Join-Path $QtDir "bin\windeployqt.exe"
    $ExePath = Join-Path $BuildDir "LiteText.exe"
    if (Test-Path $Windeployqt) {
        & $Windeployqt --no-translations --no-system-d3d-compiler --no-opengl-sw --release $ExePath
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        # Ensure Windows native Schannel TLS backend is present for HTTPS AI endpoints
        $TlsSrc = Join-Path $QtDir "plugins\tls\qschannelbackend.dll"
        $TlsDstDir = Join-Path $BuildDir "tls"
        New-Item -ItemType Directory -Force -Path $TlsDstDir | Out-Null
        if (Test-Path $TlsSrc) { Copy-Item $TlsSrc $TlsDstDir -Force }
        # Copy Qt6Test.dll for test & bench executables
        $TestDll = Join-Path $QtDir "bin\Qt6Test.dll"
        if (Test-Path $TestDll) { Copy-Item $TestDll $BuildDir -Force }
    }
}

if ($RunTests) {
    Write-Host "`n--- Running Functional Tests (E01-E04, A01-A08, D01) ---" -ForegroundColor Cyan
    & (Join-Path $BuildDir "LiteText_tests.exe") -o -,txt -v1
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

if ($RunBench) {
    Write-Host "`n--- Running Performance Benchmark (P01-P07) ---" -ForegroundColor Cyan
    & (Join-Path $BuildDir "LiteText_bench.exe")
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
