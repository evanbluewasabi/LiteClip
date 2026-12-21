; LiteClip installer (Inno Setup 6). Build it with: node scripts/installer.mjs
; Per-user install: no administrator rights, installs to %LOCALAPPDATA%\Programs\LiteClip.
; Upgrades close a running LiteClip first (its tray Exit command). Uninstall never touches clips.

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#ifndef SourceExe
  #define SourceExe "..\build\release\LiteClip.exe"
#endif
#ifdef WizardLarge
  ; set by scripts/installer.mjs (made from the app icon by installer/make-images.ps1)
#endif
#ifndef OutputDir
  #define OutputDir "..\dist"
#endif

[Setup]
; Never change AppId: Windows uses it to recognize upgrades and the uninstall entry.
AppId={{6A69C9DC-120A-4007-9F79-4CAECE1E19E5}
AppName=LiteClip
AppVersion={#AppVersion}
AppVerName=LiteClip {#AppVersion}
AppPublisher=LiteClip
VersionInfoVersion={#AppVersion}
VersionInfoDescription=LiteClip Setup
DefaultDirName={autopf}\LiteClip
DefaultGroupName=LiteClip
DisableProgramGroupPage=yes
DisableDirPage=auto
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.19041
OutputDir={#OutputDir}
OutputBaseFilename=LiteClip-{#AppVersion}-Setup
SetupIconFile=..\res\LiteClip.ico
LicenseFile=..\LICENSE
UninstallDisplayIcon={app}\LiteClip.exe
UninstallDisplayName=LiteClip
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
#ifdef WizardLarge
WizardImageFile={#WizardLarge}
WizardSmallImageFile={#WizardSmall}
WizardImageStretch=no
#endif
; LiteClip is closed by the code below (Restart Manager cannot close a tray app cleanly).
CloseApplications=no
RestartApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#SourceExe}"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "..\docs\LIMITATIONS.md"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "..\docs\THIRD_PARTY_NOTICES.md"; DestDir: "{app}\docs"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\LiteClip"; Filename: "{app}\LiteClip.exe"
Name: "{autodesktop}\LiteClip"; Filename: "{app}\LiteClip.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\LiteClip.exe"; Description: "{cm:LaunchProgram,LiteClip}"; Flags: nowait postinstall skipifsilent

[Code]
const
  WM_COMMAND = $0111;
  ID_TRAY_EXIT = 2005;  { res/resource.h }

{ /TESTMODE=1 (automated tests only): leave a running LiteClip and its startup entry alone. }
function TestMode(): Boolean;
begin
  Result := ExpandConstant('{param:TESTMODE|0}') = '1';
end;

{ Asks a running LiteClip to exit the way its tray menu does (it finishes a clip being saved). }
function CloseRunningLiteClip(): Boolean;
var
  Wnd: HWND;
  I: Integer;
begin
  Result := True;
  if TestMode() then exit;
  Wnd := FindWindowByClassName('LiteClipMainWindow');
  if Wnd = 0 then exit;
  PostMessage(Wnd, WM_COMMAND, ID_TRAY_EXIT, 0);
  for I := 1 to 75 do begin
    Sleep(200);
    if FindWindowByClassName('LiteClipMainWindow') = 0 then begin
      Sleep(500);  { let the process finish exiting }
      exit;
    end;
  end;
  Result := False;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  if CloseRunningLiteClip() then
    Result := ''
  else
    Result := 'LiteClip is still running. Exit it from its icon in the notification area, then run Setup again.';
end;

function InitializeUninstall(): Boolean;
begin
  Result := CloseRunningLiteClip();
  if not Result then
    MsgBox('LiteClip is still running. Exit it from its icon in the notification area, then uninstall again.', mbError, MB_OK);
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Data: String;
begin
  if (CurUninstallStep <> usPostUninstall) or TestMode() then exit;
  { "Start LiteClip when I sign in" }
  RegDeleteValue(HKEY_CURRENT_USER, 'Software\Microsoft\Windows\CurrentVersion\Run', 'LiteClip');
  Data := ExpandConstant('{localappdata}\LiteClip');
  if DirExists(Data) and not UninstallSilent() then
    if MsgBox('Also remove LiteClip''s settings, logs and chosen sounds?' + #13#10#13#10 +
              'Your clips are not removed.', mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
      DelTree(Data, True, True, True);
end;
