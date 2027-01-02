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
    (Join-Path $Root "third_party/test-tools/Lib/site-packages/cmake/data/bin/cmake.exe"),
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
    $ProgramFilesX86 = ${env:ProgramFiles(x86)}
    if (-not $ProgramFilesX86) { $ProgramFilesX86 = "C:/Program Files (x86)" }
    $Vswhere = Join-Path $ProgramFilesX86 "Microsoft Visual Studio/Installer/vswhere.exe"
    if (Test-Path -LiteralPath $Vswhere) {
        $VsRoot = & $Vswhere -latest -products '*' -version "[17.0,18.0)" -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if (-not $VsRoot) {
            $VsRoot = & $Vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        }
        if ($VsRoot) { $Vcvars = Join-Path $VsRoot "VC/Auxiliary/Build/vcvars64.bat" }
    }
    if (-not $Vcvars) { $Vcvars = Join-Path $ProgramFilesX86 "Microsoft Visual Studio/2022/BuildTools/VC/Auxiliary/Build/vcvars64.bat" }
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

# 同一构建子目录不能并发构建：ninja 的 .ninja_deps/.ninja_log 与产物会被互相破坏。
# 锁文件放在 build/ 下（位于 $BuildDir 外），用规范化路径哈希命名，避免大小写/斜杠写法绕过互斥。
New-Item -ItemType Directory -Force -Path $BuildRoot | Out-Null
$NormDirBytes = [Text.Encoding]::UTF8.GetBytes($BuildDir.TrimEnd('\', '/').ToLowerInvariant())
$Sha = [Security.Cryptography.SHA256]::Create()
try {
    $HashHex = ([BitConverter]::ToString($Sha.ComputeHash($NormDirBytes)) -replace '-', '').Substring(0, 12).ToLowerInvariant()
} finally {
    $Sha.Dispose()
}
$LockPath = Join-Path $BuildRoot ".build.$HashHex.lock"
$LockStream = $null
try {
    # 使用 FileShare::Read 以便并发进程能读取占用者 PID 给出明确提示；写锁依然排他。
    $LockStream = [IO.File]::Open($LockPath, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::Read)
    $LockStream.SetLength(0)
    $PidBytes = [Text.Encoding]::ASCII.GetBytes("$PID`n")
    $LockStream.Write($PidBytes, 0, $PidBytes.Length)
    $LockStream.Flush()
} catch [IO.IOException] {
    if ($LockStream) { $LockStream.Dispose(); $LockStream = $null }
    $HResult = $_.Exception.HResult
    if ($HResult -eq -2147024864 -or $HResult -eq -2147024863) {
        $OwnerPid = ""
        try {
            $ReaderStream = [IO.File]::Open($LockPath, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
            try {
                $Sr = New-Object IO.StreamReader($ReaderStream)
                $OwnerPid = $Sr.ReadToEnd().Trim()
            } finally { $ReaderStream.Dispose() }
        } catch {}
        $PidNote = if ($OwnerPid) { "，占用 PID: $OwnerPid" } else { "" }
        throw "构建目录正被占用：另一个构建仍在运行（$BuildDir$PidNote）。请等待其结束，或先结束占用进程再重试。"
    }
    throw "无法创建或写入构建锁文件（$LockPath，可能磁盘空间不足或权限受限）：$($_.Exception.Message)"
} catch {
    if ($LockStream) { $LockStream.Dispose(); $LockStream = $null }
    throw
}

$TempRoot = Join-Path $BuildDir "_tmp"
$BuildTempDir = Join-Path $TempRoot "$PID"
$PreviousPath = $env:PATH
$PreviousPlatform = $env:QT_QPA_PLATFORM
$PreviousPlatformPluginPath = $env:QT_QPA_PLATFORM_PLUGIN_PATH
$OriginalEnvironment = @{}
try {
    # 删除前已校验最终绝对路径；只清理本次明确选中的构建子目录。
    if ($Clean -and (Test-Path -LiteralPath $BuildDir)) { Remove-Item -LiteralPath $BuildDir -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null
    # MSVC 链接阶段保留系统临时目录，避免 link.exe 使用其他 TMP 时出现 LNK1104。
    $env:PATH = "$(Join-Path $QtDir 'bin');$CompilerDir;$PreviousPath"
    $CompilerOptions = @()
    if ($Toolchain -eq "MSVC") {
        # 仅导入开发环境，项目和工具路径始终以独立参数传给 CMake。
        $VcvarsPath = (Resolve-Path -LiteralPath $Vcvars).Path
        if ($VcvarsPath -match '["%\r\n]') { throw "MSVC 环境脚本路径包含非法字符。" }
        $Psi = New-Object Diagnostics.ProcessStartInfo
        $Psi.FileName = $env:ComSpec
        $Psi.Arguments = '/d /v:off /s /c ""{0}" >nul && set"' -f $VcvarsPath
        $Psi.UseShellExecute = $false
        $Psi.RedirectStandardOutput = $true
        $Psi.RedirectStandardError = $true
        $Proc = [Diagnostics.Process]::Start($Psi)
        try {
            $StdErrTask = $Proc.StandardError.ReadToEndAsync()
            $StdOut = $Proc.StandardOutput.ReadToEnd()
            $StdErr = $StdErrTask.GetAwaiter().GetResult()
            $Proc.WaitForExit()
            if ($Proc.ExitCode -ne 0) { throw "初始化 MSVC 环境失败：$StdErr" }
        } finally {
            $Proc.Dispose()
        }
        $Variables = $StdOut -split "`r?`n"
        foreach ($Line in $Variables) {
            if ($Line -match '^([^=]+)=(.*)$') {
                $Key = $Matches[1]
                $Old = [Environment]::GetEnvironmentVariable($Key)
                if ($Old -cne $Matches[2]) {
                    $OriginalEnvironment[$Key] = $Old
                    [Environment]::SetEnvironmentVariable($Key, $Matches[2])
                }
            }
        }
    } else {
        # MinGW 编译和链接也要写入临时文件，使用与部署、测试相同的独立目录。
        New-Item -ItemType Directory -Force -Path $BuildTempDir | Out-Null
        foreach ($Key in 'TEMP', 'TMP', 'TMPDIR') {
            $OriginalEnvironment[$Key] = [Environment]::GetEnvironmentVariable($Key)
            [Environment]::SetEnvironmentVariable($Key, $BuildTempDir)
        }
        $CompilerOptions = @("-DCMAKE_CXX_COMPILER=$(Join-Path $CompilerDir 'g++.exe')")
    }
    & $CMake -S $Root -B $BuildDir -G Ninja "-DCMAKE_MAKE_PROGRAM=$Ninja" "-DCMAKE_BUILD_TYPE=$Config" "-DCMAKE_PREFIX_PATH=$QtDir" @CompilerOptions
    if ($LASTEXITCODE -ne 0) { throw "CMake 配置失败，退出码：$LASTEXITCODE" }
    & $CMake --build $BuildDir --parallel 4
    if ($LASTEXITCODE -ne 0) { throw "构建失败，退出码：$LASTEXITCODE" }

    if (-not $SkipDeploy) {
        $Windeployqt = Join-Path $QtDir "bin/windeployqt.exe"
        if (-not (Test-Path -LiteralPath $Windeployqt)) { throw "找不到 Qt 部署工具：$Windeployqt" }
        # Qt 6 MinGW 发行包不附带 *d.dll，仅 MSVC Debug 使用调试版 Qt 库。
        $UseDebugQt = ($Config -eq "Debug") -and ($Toolchain -eq "MSVC")
        $DeployConfig = if ($UseDebugQt) { "--debug" } else { "--release" }
        # 本进程独立的临时目录：并发构建或清理都不会影响这里的部署过程。
        New-Item -ItemType Directory -Force -Path $BuildTempDir | Out-Null
        $SavedTemp = $env:TEMP
        $SavedTmp = $env:TMP
        $env:TEMP = $BuildTempDir
        $env:TMP = $BuildTempDir
        try {
            & $Windeployqt --no-translations --no-system-d3d-compiler --no-opengl-sw $DeployConfig (Join-Path $BuildDir "LiteText.exe")
        } finally {
            $env:TEMP = $SavedTemp
            $env:TMP = $SavedTmp
        }
        if ($LASTEXITCODE -ne 0) { throw "Qt 部署失败，退出码：$LASTEXITCODE" }
        $TestDll = if ($UseDebugQt) { "Qt6Testd.dll" } else { "Qt6Test.dll" }
        Copy-Item -LiteralPath (Join-Path $QtDir "bin/$TestDll") -Destination $BuildDir -Force
        # 测试使用无窗口平台；部署 GUI 时 windeployqt 只自动收集 windows 平台。
        $OffscreenDll = if ($UseDebugQt) { "qoffscreend.dll" } else { "qoffscreen.dll" }
        New-Item -ItemType Directory -Force -Path (Join-Path $BuildDir "platforms") | Out-Null
        Copy-Item -LiteralPath (Join-Path $QtDir "plugins/platforms/$OffscreenDll") -Destination (Join-Path $BuildDir "platforms") -Force
    }
    if ($RunTests) {
        if (-not $env:QT_QPA_PLATFORM) { $env:QT_QPA_PLATFORM = "offscreen" }
        New-Item -ItemType Directory -Force -Path $BuildTempDir | Out-Null
        $SavedTemp = $env:TEMP
        $SavedTmp = $env:TMP
        $env:TEMP = $BuildTempDir
        $env:TMP = $BuildTempDir
        try {
            & $CMake -E env "QT_QPA_PLATFORM=$env:QT_QPA_PLATFORM" (Join-Path (Split-Path $CMake) "ctest.exe") --test-dir $BuildDir --output-on-failure
        } finally {
            $env:TEMP = $SavedTemp
            $env:TMP = $SavedTmp
        }
        if ($LASTEXITCODE -ne 0) {
            $TestExitCode = $LASTEXITCODE
            # Windows 下 QtTest 的标准输出可能为空，从本次失败套件的文本报告补充断言详情。
            $FailedTests = Join-Path $BuildDir "Testing/Temporary/LastTestsFailed.log"
            if (Test-Path -LiteralPath $FailedTests) {
                foreach ($Entry in Get-Content -LiteralPath $FailedTests -Encoding UTF8) {
                    if ($Entry -match '^\d+:LiteText_(\w+)$') {
                        $Report = Join-Path $BuildDir "$($Matches[1])-results.txt"
                        if (Test-Path -LiteralPath $Report) {
                            Write-Host "QtTest $Entry"
                            Get-Content -LiteralPath $Report -Encoding UTF8 | Write-Host
                        }
                    }
                }
            }
            throw "回归测试失败，退出码：$TestExitCode"
        }
    }
    if ($RunBench) {
        if (-not $env:QT_QPA_PLATFORM) { $env:QT_QPA_PLATFORM = "offscreen" }
        if (-not $env:QT_QPA_PLATFORM_PLUGIN_PATH) { $env:QT_QPA_PLATFORM_PLUGIN_PATH = Join-Path $QtDir "plugins/platforms" }
        New-Item -ItemType Directory -Force -Path $BuildTempDir | Out-Null
        $SavedTemp = $env:TEMP
        $SavedTmp = $env:TMP
        $env:TEMP = $BuildTempDir
        $env:TMP = $BuildTempDir
        try {
            $BenchExe = Join-Path $BuildDir "LiteText_bench.exe"
            if (-not (Test-Path -LiteralPath $BenchExe -PathType Leaf)) { throw "找不到基准程序：$BenchExe" }
            & $BenchExe --quick
            if ($LASTEXITCODE -ne 0) { throw "性能基准失败，退出码：$LASTEXITCODE" }
            $DataBench = Join-Path $BuildDir "LiteText_data_bench.exe"
            if (-not (Test-Path -LiteralPath $DataBench -PathType Leaf)) { throw "找不到数据基准程序：$DataBench" }
            & $DataBench --quick
            if ($LASTEXITCODE -ne 0) { throw "数据性能基准失败，退出码：$LASTEXITCODE" }
            $LargeBench = Join-Path $BuildDir "LiteText_large_bench.exe"
            if (-not (Test-Path -LiteralPath $LargeBench -PathType Leaf)) { throw "找不到大文件基准程序：$LargeBench" }
            & $LargeBench --quick
            if ($LASTEXITCODE -ne 0) { throw "超大文件性能基准失败，退出码：$LASTEXITCODE" }
        } finally {
            $env:TEMP = $SavedTemp
            $env:TMP = $SavedTmp
        }
    }
} finally {
    foreach ($Key in $OriginalEnvironment.Keys) {
        [Environment]::SetEnvironmentVariable($Key, $OriginalEnvironment[$Key])
    }
    $env:PATH = $PreviousPath
    $env:QT_QPA_PLATFORM = $PreviousPlatform
    $env:QT_QPA_PLATFORM_PLUGIN_PATH = $PreviousPlatformPluginPath
    # 只清理本进程自己的临时目录与锁，不碰其它并发构建的状态。
    Remove-Item -LiteralPath $BuildTempDir -Recurse -Force -ErrorAction SilentlyContinue
    if ((Test-Path -LiteralPath $TempRoot) -and -not (Get-ChildItem -LiteralPath $TempRoot -Force -ErrorAction SilentlyContinue)) {
        Remove-Item -LiteralPath $TempRoot -Force -ErrorAction SilentlyContinue
    }
    if ($LockStream) {
        $LockStream.Dispose()
        Remove-Item -LiteralPath $LockPath -Force -ErrorAction SilentlyContinue
    }
}
