; Unrecorded installer (9.10.2, ADR-0066). Built by tools\package.ps1 with Inno Setup 7.1.1:
;   ISCC /DAppVersion=<x.y.z> /DSourceDir=<out\dist\Unrecorded> /DOutputDir=<out> /DRepoRoot=<repo> Unrecorded.iss
;
; Per user, no admin: %LOCALAPPDATA%\Programs\Unrecorded, a Start-menu shortcut carrying the
; app's AppUserModelID, and nothing else registered. The unrecorded:// protocol and autostart
; stay opt-in settings in the app; the uninstaller removes them if they point at this copy, and
; asks before deleting the user's data.

#ifndef AppVersion
  #error AppVersion is required (tools\package.ps1 passes it from project(VERSION))
#endif
#ifndef SourceDir
  #error SourceDir is required
#endif
#ifndef OutputDir
  #define OutputDir "."
#endif
#ifndef RepoRoot
  #define RepoRoot "..\.."
#endif
#define AppName "Unrecorded"
#define AppExe "ytm-desktop.exe"
; Must match kAppUserModelId in app/Private/Main.cpp.
#define AppUserModelId "Unsignedhx.Unrecorded"
#define Brand RepoRoot + "\app\resources\brand"

[Setup]
; A fixed id: upgrades replace the same installation. Never change it.
AppId={{6F0C3B7E-2A4D-4B8E-9C61-5D2E8A7F1B43}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher=Odetunde Mubarak and Okpeta Daniel
AppPublisherURL=https://github.com/blackingg/ytm-desktop
AppSupportURL=https://github.com/blackingg/ytm-desktop/issues
AppUpdatesURL=https://github.com/blackingg/ytm-desktop/releases
AppCopyright=Copyright (c) 2026 Odetunde Mubarak and Okpeta Daniel
VersionInfoVersion={#AppVersion}
VersionInfoProductName={#AppName}
VersionInfoDescription={#AppName} installer
; Per-user install: no UAC prompt, nothing outside the user's profile and HKCU.
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=
DefaultDirName={localappdata}\Programs\{#AppName}
DisableProgramGroupPage=yes
UsePreviousAppDir=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
; Close a running copy (Restart Manager) before replacing its files.
CloseApplications=yes
RestartApplications=no
LicenseFile={#RepoRoot}\LICENSE
SetupIconFile={#Brand}\unrecorded.ico
UninstallDisplayIcon={app}\{#AppExe}
UninstallDisplayName={#AppName}
WizardStyle=modern
WizardImageFile={#Brand}\installer\wizard-100.bmp,{#Brand}\installer\wizard-150.bmp,{#Brand}\installer\wizard-200.bmp
WizardSmallImageFile={#Brand}\installer\wizard-small-100.bmp,{#Brand}\installer\wizard-small-150.bmp,{#Brand}\installer\wizard-small-200.bmp
OutputDir={#OutputDir}
OutputBaseFilename={#AppName}-{#AppVersion}-setup
Compression=lzma2/max
SolidCompression=yes
; Unsigned for now (no code-signing certificate yet; docs/PLATFORM_WINDOWS.md). Add SignTool= here when there is one.

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Files]
; Everything the package step staged (already checked: no PDBs, plugin allowlist, no qt.conf).
Source: "{#SourceDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
; One Start-menu entry, no folder, no desktop icon. The AppUserModelID ties the taskbar button,
; jump list and notifications to this shortcut.
Name: "{userprograms}\{#AppName}"; Filename: "{app}\{#AppExe}"; WorkingDir: "{app}"; AppUserModelID: "{#AppUserModelId}"; Comment: "Play your music"

[Run]
Filename: "{app}\{#AppExe}"; Description: "Start {#AppName}"; Flags: nowait postinstall skipifsilent

[Code]
const
  WebView2ClientKey = 'Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}';

{ True if the Evergreen WebView2 runtime is registered (per machine or per user). }
function HasWebView2(): Boolean;
var
  Version: String;
begin
  Result :=
    (RegQueryStringValue(HKLM, 'SOFTWARE\WOW6432Node\' + WebView2ClientKey, 'pv', Version) and (Version <> '') and (Version <> '0.0.0.0')) or
    (RegQueryStringValue(HKLM, 'SOFTWARE\' + WebView2ClientKey, 'pv', Version) and (Version <> '') and (Version <> '0.0.0.0')) or
    (RegQueryStringValue(HKCU, 'Software\' + WebView2ClientKey, 'pv', Version) and (Version <> '') and (Version <> '0.0.0.0'));
end;

function InitializeSetup(): Boolean;
begin
  Result := True;
  { Sign-in uses Microsoft Edge WebView2 (preinstalled on Windows 11). We never download it. }
  if (not HasWebView2()) and (not DirExists(ExpandConstant('{src}\WebView2Runtime'))) and (not WizardSilent()) then
    MsgBox('Unrecorded uses the Microsoft Edge WebView2 Runtime to sign in, and it was not found on this PC.' + #13#10#13#10 +
           'Setup will continue. Install the "Evergreen" WebView2 Runtime from Microsoft (developer.microsoft.com/microsoft-edge/webview2) before signing in.',
           mbInformation, MB_OK);
end;

{ Deletes a HKCU value or key only when it points at this installation, so another copy keeps its registration. }
procedure RemoveIfOurs(const SubKey, ValueName: String; const bWholeKey: Boolean);
var
  Command: String;
begin
  if RegQueryStringValue(HKCU, SubKey, ValueName, Command) then
    if Pos(Lowercase(ExpandConstant('{app}\{#AppExe}')), Lowercase(Command)) > 0 then
    begin
      if bWholeKey then
        RegDeleteKeyIncludingSubkeys(HKCU, 'Software\Classes\unrecorded')
      else
        RegDeleteValue(HKCU, SubKey, ValueName);
    end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Roaming, Local: String;
begin
  if CurUninstallStep = usUninstall then
  begin
    { The app's opt-in registrations (docs/PLATFORM_WINDOWS.md): protocol handler and autostart. }
    RemoveIfOurs('Software\Classes\unrecorded\shell\open\command', '', True);
    RemoveIfOurs('Software\Microsoft\Windows\CurrentVersion\Run', '{#AppName}', False);
  end;
  if CurUninstallStep = usPostUninstall then
  begin
    Roaming := ExpandConstant('{userappdata}\{#AppName}');
    Local := ExpandConstant('{localappdata}\{#AppName}');
    if (DirExists(Roaming) or DirExists(Local)) and (not UninstallSilent()) then
      { Default answer: keep. A reinstall then finds the user's sign-in, library and downloads. }
      if MsgBox('Also delete your Unrecorded data on this PC?' + #13#10#13#10 +
                'This removes your settings, your sign-in, the library copy, listening history, downloads and the audio cache ' +
                '(' + Roaming + ' and ' + Local + ').' + #13#10#13#10 +
                'Choose No to keep them for a later reinstall.',
                mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
      begin
        DelTree(Roaming, True, True, True);
        DelTree(Local, True, True, True);
      end;
  end;
end;
