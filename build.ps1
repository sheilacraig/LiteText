param(
    [ValidateSet("Release", "Debug", "RelWithDebInfo", "MinSizeRel")]
    [string]$Config = "Release",
    [string]$OutSubDir = "",
    [ValidateSet("Auto", "MSVC", "MinGW")]
    [string]$Toolchain = "Auto",
    [string]$QtDir = "",
    [string]$CompilerDir = "",
    [string]$Vcvars = "",
    [string]$CMake = "",
    [string]$Ninja = "",
    [switch]$Clean,
    [switch]$SkipDeploy,
    [switch]$RunTests,
    [switch]$RunBench
)

$ErrorActionPreference = "Stop"
$Root = [IO.Path]::GetFullPath($PSScriptRoot)
$Sub = if ([string]::IsNullOrWhiteSpace($OutSubDir)) { $Config } else { $OutSubDir }
$BuildRoot = Join-Path $Root "build"
$BuildDir = [IO.Path]::GetFullPath((Join-Path $BuildRoot $Sub))
if (-not $BuildDir.StartsWith($BuildRoot + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
    throw "输出目录必须位于项目 build 目录内：$BuildDir"
}

function Resolve-BuildTool([string]$ExplicitPath, [string]$Name, [string[]]$Candidates) {
    if ($ExplicitPath) {
        if (Test-Path -LiteralPath $ExplicitPath -PathType Leaf) { return (Resolve-Path -LiteralPath $ExplicitPath).Path }
        throw "找不到工具：$ExplicitPath"
    }
    $Found = Get-Command $Name -ErrorAction SilentlyContinue
    if ($Found) { return $Found.Source }
    foreach ($Candidate in $Candidates) {
        if (Test-Path -LiteralPath $Candidate -PathType Leaf) { return $Candidate }
    }
    throw "找不到 $Name，请通过脚本参数指定路径。"
}

$CMakeCandidates = @(
    (Join-Path $Root "third_party/test-tools/Scripts/cmake.exe"),
    "C:/Program Files/CMake/bin/cmake.exe"
)
$CMake = Resolve-BuildTool $CMake "cmake.exe" $CMakeCandidates
$NinjaCandidates = @(
    (Join-Path $Root "third_party/test-tools/Scripts/ninja.exe"),
    "C:/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe"
)
$Ninja = Resolve-BuildTool $Ninja "ninja.exe" $NinjaCandidates
if (-not $QtDir) {
    $QtCandidates = switch ($Toolchain) {
        "MSVC" { @("third_party/qt/6.8.3/msvc2022_64") }
        "MinGW" { @("third_party/qt/6.8.3/mingw_64") }
        default { @("third_party/qt/6.8.3/msvc2022_64", "third_party/qt/6.8.3/mingw_64") }
    }
    foreach ($Candidate in $QtCandidates) {
        $CandidatePath = Join-Path $Root $Candidate
        if (Test-Path -LiteralPath $CandidatePath) { $QtDir = $CandidatePath; break }
    }
}
if (-not $QtDir -or -not (Test-Path -LiteralPath (Join-Path $QtDir "lib/cmake/Qt6/Qt6Config.cmake"))) {
    throw "找不到 Qt，请通过 -QtDir 指定完整的 Qt 开发包目录。"
}
$QtDir = (Resolve-Path -LiteralPath $QtDir).Path
if ($Toolchain -eq "Auto") {
    $Toolchain = if (Test-Path -LiteralPath (Join-Path $QtDir "lib/libQt6Core.a")) { "MinGW" } else { "MSVC" }
}
if ($Toolchain -eq "MSVC" -and -not $Vcvars) {
    $Vswhere = "C:/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe"
    if (Test-Path -LiteralPath $Vswhere) {
        $VsRoot = & $Vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($VsRoot) { $Vcvars = Join-Path $VsRoot "VC/Auxiliary/Build/vcvars64.bat" }
    }
    if (-not $Vcvars) { $Vcvars = "C:/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/VC/Auxiliary/Build/vcvars64.bat" }
}
if ($Toolchain -eq "MSVC" -and -not (Test-Path -LiteralPath $Vcvars -PathType Leaf)) {
    throw "找不到 MSVC 环境脚本，请通过 -Vcvars 指定 vcvars64.bat。"
}
if ($Toolchain -eq "MinGW" -and -not $CompilerDir) {
    $BundledCompiler = Join-Path $Root "third_party/qt/Tools/mingw1310_64/bin"
    $SystemCompiler = Get-Command g++.exe -ErrorAction SilentlyContinue
    $CompilerDir = if (Test-Path -LiteralPath $BundledCompiler) { $BundledCompiler } elseif ($SystemCompiler) { Split-Path $SystemCompiler.Source } else { "" }
}
if ($Toolchain -eq "MinGW" -and (-not $CompilerDir -or -not (Test-Path -LiteralPath (Join-Path $CompilerDir "g++.exe")))) {
    throw "找不到 MinGW 编译器，请通过 -CompilerDir 指定 bin 目录。"
}

# 删除前已校验最终绝对路径；只清理本次明确选中的构建子目录。
if ($Clean -and (Test-Path -LiteralPath $BuildDir)) { Remove-Item -LiteralPath $BuildDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null
# windeployqt 会把子进程输出重定向到临时文件；部分机器的系统临时目录会让子进程日志写入失败，
# 统一改用构建目录内的临时目录，避免依赖系统 Temp 的状态。
$BuildTempDir = Join-Path $BuildDir "_tmp"
New-Item -ItemType Directory -Force -Path $BuildTempDir | Out-Null
$PreviousPath = $env:PATH
$PreviousPlatform = $env:QT_QPA_PLATFORM
$PreviousTemp = $env:TEMP
$PreviousTmp = $env:TMP
try {
    $env:TEMP = $BuildTempDir
    $env:TMP = $BuildTempDir
    $env:PATH = "$(Join-Path $QtDir 'bin');$CompilerDir;$PreviousPath"
    if ($Toolchain -eq "MSVC") {
        $BatPath = Join-Path $BuildDir "_run_build.cmd"
        $Batch = @"
@echo off
chcp 65001 > nul
set VSLANG=1033
call "$Vcvars"
if errorlevel 1 exit /b 1
"$CMake" -S "$Root" -B "$BuildDir" -G Ninja -DCMAKE_MAKE_PROGRAM="$Ninja" -DCMAKE_BUILD_TYPE=$Config -DCMAKE_PREFIX_PATH="$QtDir"
if errorlevel 1 exit /b 1
"$CMake" --build "$BuildDir" --parallel
exit /b %errorlevel%
"@
        [IO.File]::WriteAllText($BatPath, $Batch, [Text.UTF8Encoding]::new($false))
        & cmd.exe /d /c "`"$BatPath`""
        if ($LASTEXITCODE -ne 0) { throw "MSVC 构建失败，退出码：$LASTEXITCODE" }
    } else {
        & $CMake -S $Root -B $BuildDir -G Ninja "-DCMAKE_MAKE_PROGRAM=$Ninja" "-DCMAKE_BUILD_TYPE=$Config" "-DCMAKE_PREFIX_PATH=$QtDir" "-DCMAKE_CXX_COMPILER=$(Join-Path $CompilerDir 'g++.exe')"
        if ($LASTEXITCODE -ne 0) { throw "CMake 配置失败，退出码：$LASTEXITCODE" }
        & $CMake --build $BuildDir --parallel 4
        if ($LASTEXITCODE -ne 0) { throw "构建失败，退出码：$LASTEXITCODE" }
    }

    if (-not $SkipDeploy) {
        $Windeployqt = Join-Path $QtDir "bin/windeployqt.exe"
        if (-not (Test-Path -LiteralPath $Windeployqt)) { throw "找不到 Qt 部署工具：$Windeployqt" }
        $DeployConfig = if ($Config -eq "Debug") { "--debug" } else { "--release" }
        & $Windeployqt --no-translations --no-system-d3d-compiler --no-opengl-sw $DeployConfig (Join-Path $BuildDir "LiteText.exe")
        if ($LASTEXITCODE -ne 0) { throw "Qt 部署失败，退出码：$LASTEXITCODE" }
        $TestDll = if ($Config -eq "Debug") { "Qt6Testd.dll" } else { "Qt6Test.dll" }
        Copy-Item -LiteralPath (Join-Path $QtDir "bin/$TestDll") -Destination $BuildDir -Force
        # 测试使用无窗口平台；部署 GUI 时 windeployqt 只自动收集 windows 平台。
        $OffscreenDll = if ($Config -eq "Debug") { "qoffscreend.dll" } else { "qoffscreen.dll" }
        Copy-Item -LiteralPath (Join-Path $QtDir "plugins/platforms/$OffscreenDll") -Destination (Join-Path $BuildDir "platforms") -Force
    }
    if ($RunTests) {
        if (-not $env:QT_QPA_PLATFORM) { $env:QT_QPA_PLATFORM = "offscreen" }
        & $CMake -E env "QT_QPA_PLATFORM=$env:QT_QPA_PLATFORM" (Join-Path (Split-Path $CMake) "ctest.exe") --test-dir $BuildDir --output-on-failure
        if ($LASTEXITCODE -ne 0) { throw "回归测试失败，退出码：$LASTEXITCODE" }
    }
    if ($RunBench) {
        & (Join-Path $BuildDir "LiteText_bench.exe")
        if ($LASTEXITCODE -ne 0) { throw "性能基准失败，退出码：$LASTEXITCODE" }
    }
} finally {
    $env:PATH = $PreviousPath
    $env:QT_QPA_PLATFORM = $PreviousPlatform
    $env:TEMP = $PreviousTemp
    $env:TMP = $PreviousTmp
    # 临时目录只服务于本次构建；为空时移除，避免交付目录里残留空文件夹。
    if (Test-Path -LiteralPath $BuildTempDir) {
        if (-not (Get-ChildItem -LiteralPath $BuildTempDir -Force -ErrorAction SilentlyContinue)) {
            Remove-Item -LiteralPath $BuildTempDir -Force -ErrorAction SilentlyContinue
        }
    }
}
