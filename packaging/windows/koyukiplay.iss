; Built by build_installer.ps1, which passes AppVersion, StageDir and OutputDir.
; Installs for the current user, so Windows does not ask for an administrator.

[Setup]
AppId={{7C1B6C0E-52E4-4B0B-9C57-6D2F0E8A41B3}
AppName=KoyukiPlay
AppVersion={#AppVersion}
AppPublisher=deryana
AppPublisherURL=https://github.com/deriana/koyukiplay
DefaultDirName={autopf}\KoyukiPlay
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
OutputDir={#OutputDir}
OutputBaseFilename=KoyukiPlay-{#AppVersion}-setup
SetupIconFile=..\..\assets\logo\koyukiplay.ico
UninstallDisplayIcon={app}\koyukiplay.exe
UninstallDisplayName=KoyukiPlay
WizardStyle=modern
Compression=lzma2/max
SolidCompression=yes
CloseApplications=yes
RestartApplications=no

[Tasks]
Name: "openwith"; Description: "List KoyukiPlay under ""Open with"" for video and audio files"
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; Flags: unchecked

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs

[Icons]
Name: "{autoprograms}\KoyukiPlay"; Filename: "{app}\koyukiplay.exe"
Name: "{autodesktop}\KoyukiPlay"; Filename: "{app}\koyukiplay.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\koyukiplay.exe"; Parameters: "--register"; Tasks: openwith
Filename: "{app}\koyukiplay.exe"; Description: "{cm:LaunchProgram,KoyukiPlay}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{app}\koyukiplay.exe"; Parameters: "--unregister"; RunOnceId: "Unregister"
