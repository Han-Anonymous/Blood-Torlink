; Torlink Desktop installer script (Inno Setup 6.3+).
; Build with: ISCC.exe /DMyAppVersion=0.6.0 installer\Torlink.iss
#ifndef MyAppVersion
#define MyAppVersion "0.0.0"
#endif

#define MyAppName "Torlink Desktop"
#define MyAppExeName "torlink.exe"
#define MyAppPublisher "Torlink Desktop"

[Setup]
AppId={{9B0D7F5A-4E2C-4F73-B1A6-6C3D8E9F0A12}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
DefaultDirName={localappdata}\Programs\Torlink
DefaultGroupName={#MyAppName}
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
OutputDir=..\dist
OutputBaseFilename=Blood-Torlink-Setup-{#MyAppVersion}
SetupIconFile=..\assets\torlink.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
CloseApplications=yes
RestartApplications=no
AllowNoIcons=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"
Name: "autostart"; Description: "Run Torlink Background at sign-in (prefetch cache and updates on unmetered Wi-Fi)"; GroupDescription: "Background service:"; Flags: checkedonce

[Files]
Source: "..\dist\torlink.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\torlink-cli.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\tools\aria2c.exe"; DestDir: "{app}\tools"; Flags: ignoreversion
Source: "..\dist\tools\aria2c-COPYING.txt"; DestDir: "{app}\tools"; Flags: ignoreversion
Source: "..\dist\tools\aria2c-AUTHORS.txt"; DestDir: "{app}\tools"; Flags: ignoreversion
Source: "..\dist\tools\mpv.exe"; DestDir: "{app}\tools"; Flags: ignoreversion
Source: "..\dist\tools\mpv-COPYING.txt"; DestDir: "{app}\tools"; Flags: ignoreversion
Source: "..\dist\tools\mpv-Copyright.txt"; DestDir: "{app}\tools"; Flags: ignoreversion
Source: "..\dist\tools\mpv-README.txt"; DestDir: "{app}\tools"; Flags: ignoreversion
Source: "..\dist\tools\tinyasr.exe"; DestDir: "{app}\tools"; Flags: ignoreversion
Source: "..\dist\tools\tinyasr-LICENSE.txt"; DestDir: "{app}\tools"; Flags: ignoreversion
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\docs\AI.md"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "..\THIRD-PARTY.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{group}\Uninstall {#MyAppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Software\Torlink"; ValueType: string; ValueName: "InstallDir"; ValueData: "{app}"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Torlink"; ValueType: string; ValueName: "Version"; ValueData: "{#MyAppVersion}"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "Torlink Background"; ValueData: """{app}\{#MyAppExeName}"" --prefetch"; Tasks: autostart; Flags: uninsdeletevalue

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent

[Code]
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
  begin
    RegDeleteValue(HKEY_CURRENT_USER, 'Software\Microsoft\Windows\CurrentVersion\Run', 'Torlink Background');
    RegDeleteValue(HKEY_CURRENT_USER, 'Software\Microsoft\Windows\CurrentVersion\Run', 'Torlink Stream Server');
  end;
end;
