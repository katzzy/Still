[Setup]
AppId={{F964EE3B-623A-49E3-B96C-89358BDA17A3}
AppName=Still Terminal
AppVersion={#StillVersion}
AppPublisher=Still Terminal contributors
AppPublisherURL=https://github.com/katzzy/Still
DefaultDirName={localappdata}\Programs\Still Terminal
DefaultGroupName=Still Terminal
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
MinVersion=10.0.19045
UninstallDisplayIcon={app}\Still.exe
SetupIconFile=..\src\still.ico
LicenseFile={#PayloadDir}\LICENSE
Compression=lzma2
SolidCompression=yes
RestartApplications=no
VersionInfoVersion={#StillVersion}.0
VersionInfoProductVersion={#StillVersion}.0

[Files]
Source: "{#PayloadDir}\*"; DestDir: "{app}"; Flags: ignoreversion

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Icons]
Name: "{group}\Still Terminal"; Filename: "{app}\Still.exe"; WorkingDir: "{app}"
Name: "{autodesktop}\Still Terminal"; Filename: "{app}\Still.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\Still.exe"; Description: "{cm:LaunchProgram,Still Terminal}"; Flags: nowait postinstall skipifsilent
