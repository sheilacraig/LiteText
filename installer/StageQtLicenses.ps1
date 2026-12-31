param(
    [Parameter(Mandatory)][string]$QtDir,
    [Parameter(Mandatory)][string]$StageDir
)
$ErrorActionPreference = 'Stop'
$version = '6.8.3'
$licenses = Join-Path $StageDir 'LICENSES'
New-Item -ItemType Directory -Path $licenses -Force | Out-Null

$hashes = @{
    'LGPL-3.0-only' = 'da7eabb7bafdf7d3ae5e9f223aa5bdc1eece45ac569dc21b3b037520b4464768'
    'GPL-3.0-only' = '8ceb4b9ee5adedde47b31e975c1d90c73ad27b6b165a1dcd80c7c545eb65b903'
}
foreach ($id in $hashes.Keys) {
    $path = Join-Path $licenses "Qt-$id.txt"
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot "qt-licenses/Qt-$id.txt") -Destination $path
    if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $hashes[$id]) {
        throw "Qt license SHA256 mismatch ($id)"
    }
}
foreach ($module in 'qtbase', 'qt5compat', 'qtsvg') {
    Copy-Item -LiteralPath (Join-Path $QtDir "sbom/$module-$version.spdx") -Destination $licenses
}
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'qt-licenses/Qt-NOTICE.txt') -Destination $licenses
