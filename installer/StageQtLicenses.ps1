param(
    [Parameter(Mandatory)][string]$QtDir,
    [Parameter(Mandatory)][string]$StageDir
)
$ErrorActionPreference = 'Stop'
$version = '6.8.3'
$licenses = Join-Path $StageDir 'LICENSES'
New-Item -ItemType Directory -Path $licenses -Force | Out-Null

# 固定与 CI 的 Qt 二进制对应的版本和原文哈希，缺少材料时阻止发布。
$hashes = @{
    'LGPL-3.0-only' = 'da7eabb7bafdf7d3ae5e9f223aa5bdc1eece45ac569dc21b3b037520b4464768'
    'GPL-3.0-only' = '8ceb4b9ee5adedde47b31e975c1d90c73ad27b6b165a1dcd80c7c545eb65b903'
}
foreach ($id in $hashes.Keys) {
    $path = Join-Path $licenses "Qt-$id.txt"
    Invoke-WebRequest -Uri "https://raw.githubusercontent.com/qt/qtbase/v$version/LICENSES/$id.txt" -OutFile $path -TimeoutSec 45
    if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $hashes[$id]) {
        throw "Qt 许可证校验失败 $id"
    }
}
foreach ($module in 'qtbase', 'qt5compat', 'qtsvg') {
    Copy-Item -LiteralPath (Join-Path $QtDir "sbom/$module-$version.spdx") -Destination $licenses
}
@"
LiteText 使用 Qt $version 动态库和插件。
Copyright (C) The Qt Company Ltd. and other contributors.
Qt 以 GNU LGPL 第三版提供，许可证全文见同目录的 Qt-LGPL-3.0-only.txt 和 Qt-GPL-3.0-only.txt。
可替换为接口兼容的 Qt 动态库，可为调试对这些库的修改进行逆向工程。
Qt 源码 https://download.qt.io/archive/qt/6.8/$version/submodules/
第三方组件、作者和许可证信息见随附的 SPDX 清单。
第三方许可声明 https://doc.qt.io/qt-6.8/licenses-used-in-qt.html
"@ | Set-Content -LiteralPath (Join-Path $licenses 'Qt-NOTICE.txt') -Encoding utf8NoBOM
