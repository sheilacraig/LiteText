#ifndef MyAppVersion
  #define MyAppVersion "0.1.1"
#endif
#ifndef SourceDir
  #define SourceDir "..\dist\LiteText"
#endif
#ifndef OutputDir
  #define OutputDir "..\dist"
#endif

#define MyAppName "LiteText"
#define MyAppPublisher "LiteText"
#define MyAppURL "https://github.com/sheilacraig/LiteText"
#define MyAppExeName "LiteText.exe"
#define TextProgId "LiteText.Text"
#define OpenTextCommand '"""{app}\' + MyAppExeName + '"" -- ""%1"""'

[Setup]
AppId={{8E6B9C42-4F3A-4B61-9C2D-7A1E5F308D14}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}/issues
AppUpdatesURL={#MyAppURL}/releases
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
AllowNoIcons=yes
LicenseFile=..\LICENSE
PrivilegesRequiredOverridesAllowed=dialog
OutputDir={#OutputDir}
OutputBaseFilename=LiteText-Setup-{#MyAppVersion}-x64
SetupIconFile=..\src\LiteText.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
Compression=lzma2/ultra64
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
WizardStyle=modern
DisableProgramGroupPage=yes
ChangesAssociations=yes
LanguageDetectionMethod=uilanguage
UsePreviousLanguage=no
ShowLanguageDialog=no

[Languages]
; 第一项是未匹配到 Windows 显示语言时的默认语言。
Name: "english"; MessagesFile: "compiler:Default.isl"
; 中文资源来自 jrsoftware/issrc 的 6ef32198ef1f7b7b375cd4b6b90896c2a58eb4c2。
Name: "chinese"; MessagesFile: "Languages\ChineseSimplified.isl"
Name: "chinese_tw"; MessagesFile: "Languages\ChineseSimplified.isl"

[LangOptions]
; Inno Setup 不跨简繁匹配，繁体中文系统也使用同一套简体中文界面。
chinese_tw.LanguageID=$0404

[CustomMessages]
english.TextDocument=LiteText Text Document
english.TextDescription=Open and edit plain text files in LiteText.
english.SetDefault=Open Windows Settings to choose LiteText as the default app for .txt files
chinese.TextDocument=LiteText 文本文档
chinese.TextDescription=使用 LiteText 打开和编辑纯文本文件。
chinese.SetDefault=打开 Windows 设置，将 LiteText 选为 .txt 文件的默认应用
chinese_tw.TextDocument=LiteText 文本文档
chinese_tw.TextDescription=使用 LiteText 打开和编辑纯文本文件。
chinese_tw.SetDefault=打开 Windows 设置，将 LiteText 选为 .txt 文件的默认应用

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#SourceDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Registry]
; HKA 随安装范围写入当前用户或整台电脑。只向共享键添加自己的值，保留系统默认程序。
Root: HKA; Subkey: "Software\Classes\{#TextProgId}"; ValueType: string; ValueName: ""; ValueData: "{cm:TextDocument}"; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Classes\{#TextProgId}\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\{#MyAppExeName}"",0"
Root: HKA; Subkey: "Software\Classes\{#TextProgId}\shell\open\command"; ValueType: string; ValueName: ""; ValueData: {#OpenTextCommand}
Root: HKA; Subkey: "Software\Classes\.txt\OpenWithProgids"; ValueType: string; ValueName: "{#TextProgId}"; ValueData: ""; Flags: uninsdeletevalue uninsdeletekeyifempty
Root: HKA; Subkey: "Software\Classes\Applications\{#MyAppExeName}"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "{#MyAppName}"; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Classes\Applications\{#MyAppExeName}\SupportedTypes"; ValueType: string; ValueName: ".txt"; ValueData: ""
Root: HKA; Subkey: "Software\Classes\Applications\{#MyAppExeName}\shell\open\command"; ValueType: string; ValueName: ""; ValueData: {#OpenTextCommand}
Root: HKA; Subkey: "Software\LiteText"; Flags: uninsdeletekeyifempty
Root: HKA; Subkey: "Software\LiteText\Capabilities"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{#MyAppName}"; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\LiteText\Capabilities"; ValueType: string; ValueName: "ApplicationDescription"; ValueData: "{cm:TextDescription}"
Root: HKA; Subkey: "Software\LiteText\Capabilities"; ValueType: string; ValueName: "ApplicationIcon"; ValueData: """{app}\{#MyAppExeName}"",0"
Root: HKA; Subkey: "Software\LiteText\Capabilities\FileAssociations"; ValueType: string; ValueName: ".txt"; ValueData: "{#TextProgId}"
Root: HKA; Subkey: "Software\RegisteredApplications"; ValueType: string; ValueName: "{#MyAppName}"; ValueData: "Software\LiteText\Capabilities"; Flags: uninsdeletevalue

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent
Filename: "{code:DefaultAppsUri}"; Description: "{cm:SetDefault}"; Flags: nowait postinstall shellexec skipifsilent unchecked

[Code]
function DefaultAppsUri(Param: String): String;
var
  Version: TWindowsVersion;
begin
  Result := 'ms-settings:defaultapps';
  GetWindowsVersionEx(Version);
  if Version.Build >= 22000 then
  begin
    if IsAdminInstallMode then
      Result := Result + '?registeredAppMachine={#MyAppName}'
    else
      Result := Result + '?registeredAppUser={#MyAppName}';
  end;
end;
