; SpotSearching 免安装标识（unpackaged）安装包。
; 由 scripts/package.ps1 调用：/DAppVersion=... /DAppVersionQuad=... /DStageDir=... /DOutputDir=...
; 安装到当前用户目录，不需要管理员权限；升级直接覆盖，用户数据保留在 %LOCALAPPDATA%\SpotSearching。

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#ifndef AppVersionQuad
  #define AppVersionQuad "0.0.0.0"
#endif
#ifndef StageDir
  #define StageDir "..\out\package\stage"
#endif
#ifndef OutputDir
  #define OutputDir "..\out\package"
#endif

#define AppName "SpotSearching"
#define AppExeName "SpotSearching.exe"
#define AppIdValue "{{8B0C4A6E-2F3D-4B8A-9C1D-7E5F6A2B3C4D}"

[Setup]
AppId={#AppIdValue}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppName}
DefaultDirName={localappdata}\Programs\{#AppName}
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
OutputDir={#OutputDir}
OutputBaseFilename={#AppName}-Setup-{#AppVersion}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
CloseApplications=force
RestartApplications=no
UninstallDisplayName={#AppName}
UninstallDisplayIcon={app}\{#AppExeName}
VersionInfoVersion={#AppVersionQuad}
VersionInfoProductName={#AppName}
VersionInfoProductVersion={#AppVersion}

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
#if FileExists(AddBackslash(CompilerPath) + "Languages\ChineseSimplified.isl")
Name: "zhcn"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"
#endif

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\{#AppExeName}"
Name: "{group}\{cm:UninstallProgram,{#AppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExeName}"; Tasks: desktopicon

[Run]
; 交互式安装：勾选“运行”时打开设置窗口。
Filename: "{app}\{#AppExeName}"; Description: "{cm:LaunchProgram,{#AppName}}"; Flags: nowait postinstall skipifsilent; Check: not WizardSilent
; 静默更新/回滚：安装完成后以托盘模式重新启动，不弹设置窗口。
Filename: "{app}\{#AppExeName}"; Parameters: "--startup"; Flags: nowait runhidden; Check: WizardSilent

[Code]
procedure CurStepChanged(CurStep: TSetupStep);
var
  CacheDir: String;
  Target: String;
begin
  if CurStep = ssPostInstall then
  begin
    { 保留安装包副本：应用可用它回滚到该版本（回滚列表来自这个目录）。
      从缓存目录直接升级时源与目标相同，跳过复制避免覆盖正在运行的安装器。 }
    CacheDir := ExpandConstant('{localappdata}\SpotSearching\update\cache');
    ForceDirectories(CacheDir);
    Target := CacheDir + '\{#AppName}-Setup-{#AppVersion}.exe';
    if CompareText(ExpandConstant('{srcexe}'), Target) <> 0 then
      FileCopy(ExpandConstant('{srcexe}'), Target, False);
  end;
end;
