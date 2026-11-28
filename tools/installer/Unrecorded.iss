; Unrecorded installer (9.10.2, ADR-0086). Built by tools\package.ps1 with Inno Setup 7.1.1:
;   ISCC /DAppVersion=<x.y.z> /DSourceDir=<out\dist\Unrecorded> /DOutputDir=<out> /DRepoRoot=<repo> Unrecorded.iss
;   signed builds add: /DSign=1 "/Sunrecorded=<powershell> -File <repo>\tools\sign-file.ps1 $f"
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
; Plain-text licence made by tools\installer\license-to-text.ps1 (package.ps1 passes it); the
; repository's LICENSE is Markdown, which the licence page would show with its marks.
#ifndef LicenseText
  #define LicenseText RepoRoot + "\LICENSE"
#endif
#define AppName "Unrecorded"
#define AppExe "Unrecorded.exe"
; Must match kAppUserModelId in app/Private/Main.cpp.
#define AppUserModelId "Unsignedhx.Unrecorded"
#define Brand RepoRoot + "\app\resources\brand"

[Setup]
; A fixed id: upgrades replace the same installation. Never change it.
AppId={{6F0C3B7E-2A4D-4B8E-9C61-5D2E8A7F1B43}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher=Unsigned Hub
AppCopyright=Copyright (c) 2026 Unsigned Hub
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
LicenseFile={#LicenseText}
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
; Authenticode (M9-47, ADR-0144): off unless package.ps1 signs, in which case it passes
; /DSign=1 and /Sunrecorded=<tools\sign-file.ps1 $f>. ISCC then signs the uninstaller while it
; compiles and the finished setup.exe; a failed signature fails the build.
#ifdef Sign
SignTool=unrecorded
SignedUninstaller=yes
SignToolRetryCount=2
SignToolRetryDelay=2000
#else
SignedUninstaller=no
#endif

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Files]
; Everything the package step staged (already checked: no PDBs, plugin allowlist, no qt.conf).
Source: "{#SourceDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[InstallDelete]
; Builds before 2026-11-27 named the exe ytm-desktop.exe; an upgrade removes it.
Type: files; Name: "{app}\ytm-desktop.exe"

[UninstallDelete]
; An app-local WebView2 runtime the user (or a package built with -WebView2RuntimeDir) put next to the
; exe: the engine prefers it over the system copy (docs/engine/FALLBACK_PLAYER.md). Files added after
; installation aren't in the uninstall log, so name the folder; it lives inside {app}, and Inno's
; filesandordirs doesn't follow reparse points.
Type: filesandordirs; Name: "{app}\WebView2Runtime"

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
    { Qt's own disposable caches (graphics pipeline / shader cache) live under the organisation name,
      %LOCALAPPDATA%\unsignedhx\Unrecorded. Nothing personal: always removed, then the organisation
      folder if that leaves it empty (found by the clean-install test in Windows Sandbox, 2026-11-28). }
    DelTree(ExpandConstant('{localappdata}\unsignedhx\{#AppName}'), True, True, True);
    RemoveDir(ExpandConstant('{localappdata}\unsignedhx'));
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
