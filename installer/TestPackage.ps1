param(
    [Parameter(Mandatory)][string]$Directory,
    [Parameter(Mandatory)][ValidateSet('MSVC', 'MinGW')][string]$Toolchain
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath $Directory).Path
$required = @(
    'LiteText.exe', 'LICENSE', 'Scintilla-LICENSE.txt', 'Lexilla-LICENSE.txt',
    'Qt6Core.dll', 'Qt6Gui.dll', 'Qt6Widgets.dll', 'Qt6Network.dll', 'Qt6Core5Compat.dll',
    'platforms/qwindows.dll', 'tls/qschannelbackend.dll',
    'LICENSES/Qt-NOTICE.txt', 'LICENSES/Qt-LGPL-3.0-only.txt',
    'LICENSES/Qt-GPL-3.0-only.txt', 'LICENSES/qtbase-6.8.3.spdx',
    'LICENSES/qt5compat-6.8.3.spdx', 'LICENSES/qtsvg-6.8.3.spdx'
)
if ($Toolchain -eq 'MSVC') {
    $required += 'msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll'
} else {
    $required += 'libstdc++-6.dll', 'libgcc_s_seh-1.dll', 'libwinpthread-1.dll'
}
foreach ($file in $required) {
    $item = Get-Item -LiteralPath (Join-Path $root $file)
    if ($item.PSIsContainer -or $item.Length -eq 0) { throw "发布包文件无效 $file" }
}

# 仅允许使用包内依赖和系统运行库，避免开发机的 Qt 插件掩盖漏打包问题。
$start = [Diagnostics.ProcessStartInfo]::new((Join-Path $root 'LiteText.exe'), '--bench-startup')
$start.WorkingDirectory = $root
$start.UseShellExecute = $false
$start.RedirectStandardOutput = $true
$start.RedirectStandardError = $true
$start.WindowStyle = 'Hidden'
$start.Environment['PATH'] = "$env:SystemRoot\System32;$env:SystemRoot"
$start.Environment['QT_QPA_PLATFORM'] = 'windows'
$start.Environment['QT_QPA_PLATFORM_PLUGIN_PATH'] = Join-Path $root 'platforms'
$start.Environment['QT_PLUGIN_PATH'] = $root
$process = [Diagnostics.Process]::Start($start)
try {
    $output = $process.StandardOutput.ReadToEndAsync()
    $errorOutput = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit(20000)) {
        $process.Kill()
        throw "发布包启动超时 $root"
    }
    $stdoutText = $output.GetAwaiter().GetResult()
    $stderrText = $errorOutput.GetAwaiter().GetResult()
    if ($process.ExitCode -ne 0) {
        throw "发布包首屏校验失败 $root (退出码 $($process.ExitCode)): $stderrText"
    }
    $result = $stdoutText | ConvertFrom-Json
    if ($result.startupMs -le 0) { throw "发布包首屏校验失败 $root" }
    Write-Output "发布包首屏校验通过 $root ($($result.startupMs) ms)"
} finally {
    $process.Dispose()
}
