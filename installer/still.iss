#define FolderVerb "Software\Classes\Directory\shell\StillTerminal.OpenHere"
#define BackgroundVerb "Software\Classes\Directory\Background\shell\StillTerminal.OpenHere"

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
ChangesAssociations=yes
VersionInfoVersion={#StillVersion}.0
VersionInfoProductVersion={#StillVersion}.0

[Files]
Source: "{#PayloadDir}\*"; DestDir: "{app}"; Flags: ignoreversion

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "explorercontext"; Description: "Add Open Still here to File Explorer"

[Registry]
Root: HKCU; Subkey: "{#FolderVerb}"; ValueType: string; ValueData: "Open Still here"; Tasks: explorercontext; Flags: uninsdeletekey
Root: HKCU; Subkey: "{#FolderVerb}"; ValueType: string; ValueName: "Icon"; ValueData: """{app}\Still.exe"",0"; Tasks: explorercontext
Root: HKCU; Subkey: "{#FolderVerb}"; ValueType: string; ValueName: "MultiSelectModel"; ValueData: "Single"; Tasks: explorercontext
; The dot suffix protects the closing quote when Explorer supplies a drive root ending in a backslash.
Root: HKCU; Subkey: "{#FolderVerb}\command"; ValueType: string; ValueData: """{app}\Still.exe"" --working-directory ""%1\."""; Tasks: explorercontext
Root: HKCU; Subkey: "{#BackgroundVerb}"; ValueType: string; ValueData: "Open Still here"; Tasks: explorercontext; Flags: uninsdeletekey
Root: HKCU; Subkey: "{#BackgroundVerb}"; ValueType: string; ValueName: "Icon"; ValueData: """{app}\Still.exe"",0"; Tasks: explorercontext
Root: HKCU; Subkey: "{#BackgroundVerb}\command"; ValueType: string; ValueData: """{app}\Still.exe"" --working-directory ""%V\."""; Tasks: explorercontext
Root: HKCU; Subkey: "{#FolderVerb}"; Tasks: not explorercontext; Flags: deletekey
Root: HKCU; Subkey: "{#BackgroundVerb}"; Tasks: not explorercontext; Flags: deletekey

[Icons]
Name: "{group}\Still Terminal"; Filename: "{app}\Still.exe"; WorkingDir: "{app}"
Name: "{autodesktop}\Still Terminal"; Filename: "{app}\Still.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\Still.exe"; Description: "{cm:LaunchProgram,Still Terminal}"; Flags: nowait postinstall skipifsilent
