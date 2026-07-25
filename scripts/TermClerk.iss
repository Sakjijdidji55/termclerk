; TermClerk single-file Windows installer (Inno Setup 6+)
; Build: scripts\pack_installer.bat  (or ISCC.exe TermClerk.iss)

#define MyAppName "TermClerk"
#define MyAppVersion "1.0.4"
#define MyAppPublisher "TermClerk"
#define MyAppExeName "termclerk.exe"
#define MyAppURL "https://github.com/"

[Setup]
AppId={{A7C3E2F1-9B4D-4E6A-8C1F-2D5E7A9B0C3D}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
DefaultDirName={localappdata}\{#MyAppName}
DefaultGroupName={#MyAppName}
DisableProgramGroupPage=yes
; Per-user install — no admin required
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
OutputDir=..\dist
OutputBaseFilename=TermClerk-{#MyAppVersion}-Setup
SetupIconFile=..\src\img\logo.ico
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
ArchitecturesInstallIn64BitMode=x64compatible
UninstallDisplayIcon={app}\{#MyAppExeName}
InfoBeforeFile=
LicenseFile=
; Chinese + English
ShowLanguageDialog=no

[Languages]
; Official Inno builds may omit ChineseSimplified.isl — keep English wizard chrome;
; task/button copy below is already Chinese.
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式（带 Logo，点开即开终端运行）"; GroupDescription: "附加选项:"; Flags: checkedonce
Name: "addpath"; Description: "加入用户 PATH（推荐：任意终端可直接运行 termclerk）"; GroupDescription: "附加选项:"; Flags: checkedonce

[Files]
Source: "..\dist\payload\{#MyAppExeName}"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\payload\TermClerk.cmd"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\payload\logo.ico"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\payload\logo.png"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\payload\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\payload\docs\*"; DestDir: "{app}\docs"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
; Prefer launcher so WorkingDir starts at user profile; icon from logo.ico
Name: "{group}\{#MyAppName}"; Filename: "{app}\TermClerk.cmd"; IconFilename: "{app}\logo.ico"; WorkingDir: "{%USERPROFILE}"
Name: "{group}\卸载 {#MyAppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\TermClerk.cmd"; IconFilename: "{app}\logo.ico"; WorkingDir: "{%USERPROFILE}"; Tasks: desktopicon

[Run]
Filename: "{app}\TermClerk.cmd"; Description: "运行 TermClerk"; Flags: nowait postinstall skipifsilent unchecked

[Code]
function NeedsAddPath(Param: string): boolean;
var
  OrigPath: string;
begin
  if not RegQueryStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', OrigPath) then
  begin
    Result := True;
    exit;
  end;
  { look for exact path segment (case-insensitive) }
  Result := Pos(';' + UpperCase(Param) + ';', ';' + UpperCase(OrigPath) + ';') = 0;
end;

procedure EnvAddPath(Path: string);
var
  Paths: string;
begin
  if not NeedsAddPath(Path) then
    exit;
  if not RegQueryStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', Paths) then
    Paths := '';
  if Paths <> '' then
    Paths := Paths + ';' + Path
  else
    Paths := Path;
  RegWriteExpandStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', Paths);
  { Notify other apps (best-effort) }
  Log('Added to user PATH: ' + Path);
end;

procedure EnvRemovePath(Path: string);
var
  Paths: string;
  P: Integer;
  LeftPart, RightPart: string;
  Needle: string;
begin
  if not RegQueryStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', Paths) then
    exit;
  Needle := ';' + UpperCase(Path) + ';';
  P := Pos(Needle, ';' + UpperCase(Paths) + ';');
  if P = 0 then
    exit;
  { P is 1-based index into ('; + Paths + ';') }
  LeftPart := Copy(Paths, 1, P - 1);
  RightPart := Copy(Paths, P + Length(Path), Length(Paths));
  if (Length(LeftPart) > 0) and (LeftPart[Length(LeftPart)] = ';') then
    Delete(LeftPart, Length(LeftPart), 1);
  if (Length(RightPart) > 0) and (RightPart[1] = ';') then
    Delete(RightPart, 1, 1);
  if (LeftPart <> '') and (RightPart <> '') then
    Paths := LeftPart + ';' + RightPart
  else
    Paths := LeftPart + RightPart;
  RegWriteExpandStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', Paths);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
  begin
    if WizardIsTaskSelected('addpath') then
      EnvAddPath(ExpandConstant('{app}'));
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
    EnvRemovePath(ExpandConstant('{app}'));
end;
