param(
    [Parameter(Mandatory)][string]$Installer,
    [Parameter(Mandatory)][string]$Directory,
    [Parameter(Mandatory)][ValidateSet('MSVC', 'MinGW')][string]$Toolchain
)
$ErrorActionPreference = 'Stop'
$Installer = (Resolve-Path -LiteralPath $Installer).Path
$Directory = [IO.Path]::GetFullPath($Directory)
$software = 'Software'
$uninstall = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{8E6B9C42-4F3A-4B61-9C2D-7A1E5F308D14}_is1'
$choice = 'Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\.txt\UserChoice'
$progId = "$software\Classes\LiteText.Text"
$application = "$software\Classes\Applications\LiteText.exe"
$txt = "$software\Classes\.txt"
$capabilities = "$software\LiteText\Capabilities"
$registered = "$software\RegisteredApplications"

function Read-UserValue([string]$Key, [string]$Name) {
    [Microsoft.Win32.Registry]::GetValue("HKEY_CURRENT_USER\$Key", $Name, $null)
}

function Assert-UserValue([string]$Key, [string]$Name, $Expected) {
    $actual = Read-UserValue $Key $Name
    if (-not [object]::Equals($actual, $Expected)) {
        throw "注册表值不符 HKCU\$Key [$Name]，预期 <$Expected>，实际 <$actual>"
    }
}

function Assert-NoRegistration {
    foreach ($key in $progId, $application, $capabilities, $uninstall) {
        if (Test-Path -LiteralPath "HKCU:\$key") { throw "发现现有安装或残留项 HKCU\$key" }
    }
    Assert-UserValue "$txt\OpenWithProgids" 'LiteText.Text' $null
    Assert-UserValue $registered 'LiteText' $null
}

function Invoke-Setup([string]$Program, [string[]]$Options) {
    $log = Join-Path ([IO.Path]::GetTempPath()) "LiteText-$([Guid]::NewGuid()).log"
    $arguments = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', ('/LOG="{0}"' -f $log)) + $Options
    $process = Start-Process -FilePath $Program -ArgumentList $arguments -PassThru -WindowStyle Hidden
    try {
        $exited = $process.WaitForExit(90000)
        if (-not $exited) {
            try { $process.Kill() } catch {}
        }
        if (-not $exited -or $process.ExitCode -ne 0) {
            if (Test-Path -LiteralPath $log) {
                Get-Content -LiteralPath $log -Encoding utf8 | Select-String 'error|failed|message box|exception' -Context 2,6
            }
            $code = if ($exited) { $process.ExitCode } else { 'TIMEOUT' }
            throw "安装或卸载失败 $Program $Options，退出码 $code"
        }
    } finally {
        $process.Dispose()
        Remove-Item -LiteralPath $log -Force -ErrorAction SilentlyContinue
    }
}

# 限定在干净环境中运行，避免升级或卸载已有版本。
if ((Test-Path -LiteralPath $Directory) -or (Test-Path -LiteralPath "HKLM:\$uninstall")) {
    throw '请在没有安装 LiteText 的环境中使用新的测试目录'
}
Assert-NoRegistration
$originalChoice = Read-UserValue $choice 'ProgId'
$originalDefault = Read-UserValue $txt ''
$command = '"{0}\LiteText.exe" -- "%1"' -f $Directory
$icon = '"{0}\LiteText.exe",0' -f $Directory
$uninstaller = Join-Path $Directory 'unins000.exe'
$uiChinese = (Get-UICulture).TwoLetterISOLanguageName -eq 'zh'

try {
    # 首次安装和最后一次升级均自动检测，升级前刻意选择另一种语言。
    $forced = if ($uiChinese) { 'chinese', 'chinese_tw', 'english' } else { 'english', 'chinese_tw', 'chinese' }
    foreach ($language in @('auto') + $forced + 'auto') {
        $options = @('/CURRENTUSER', '/SP-', '/NOICONS', ('/DIR="{0}"' -f $Directory))
        $chinese = $uiChinese
        if ($language -ne 'auto') {
            $options += "/LANG=$language"
            $chinese = $language -ne 'english'
        }
        Invoke-Setup $Installer $options
        $document = if ($chinese) { 'LiteText 文本文档' } else { 'LiteText Text Document' }
        $description = if ($chinese) { '使用 LiteText 打开和编辑纯文本文件。' } else { 'Open and edit plain text files in LiteText.' }
        Assert-UserValue $progId '' $document
        Assert-UserValue "$progId\DefaultIcon" '' $icon
        Assert-UserValue "$progId\shell\open\command" '' $command
        Assert-UserValue "$txt\OpenWithProgids" 'LiteText.Text' ''
        Assert-UserValue $application 'FriendlyAppName' 'LiteText'
        Assert-UserValue "$application\SupportedTypes" '.txt' ''
        Assert-UserValue "$application\shell\open\command" '' $command
        Assert-UserValue $registered 'LiteText' $capabilities
        Assert-UserValue $capabilities 'ApplicationName' 'LiteText'
        Assert-UserValue $capabilities 'ApplicationDescription' $description
        Assert-UserValue $capabilities 'ApplicationIcon' $icon
        Assert-UserValue "$capabilities\FileAssociations" '.txt' 'LiteText.Text'
        Assert-UserValue $choice 'ProgId' $originalChoice
        Assert-UserValue $txt '' $originalDefault
        Write-Output "安装语言 $language，$document，.txt 关联校验通过"
    }
    & (Join-Path $PSScriptRoot 'TestPackage.ps1') -Directory $Directory -Toolchain $Toolchain
} finally {
    if (Test-Path -LiteralPath $uninstaller) { Invoke-Setup $uninstaller @() }
}
# unins000.exe 会启动临时副本执行最后一步目录清理，留出短暂窗口避免慢盘偶发竞态。
$deadline = [DateTime]::UtcNow.AddSeconds(5)
while ((Test-Path -LiteralPath (Join-Path $Directory 'LiteText.exe')) -and [DateTime]::UtcNow -lt $deadline) {
    Start-Sleep -Milliseconds 100
}
Assert-NoRegistration
if (Test-Path -LiteralPath (Join-Path $Directory 'LiteText.exe')) { throw '卸载后仍有程序文件' }
Assert-UserValue $choice 'ProgId' $originalChoice
Assert-UserValue $txt '' $originalDefault
Write-Output '卸载清理和原默认应用校验通过'
