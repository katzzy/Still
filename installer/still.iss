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
Source: "{#PayloadDir}\Still.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\ghostty-vt.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\conpty.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\OpenConsole.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\config.ini.example"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\THIRD-PARTY-LICENSES.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\README.zh-CN.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\docs\user-guide.md"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "{#PayloadDir}\docs\user-guide.zh-CN.md"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "{#PayloadDir}\docs\still-terminal.jpg"; DestDir: "{app}\docs"; Flags: ignoreversion

[InstallDelete]
Type: files; Name: "{app}\show-image.ps1"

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

[Code]
var
  ShellPage: TInputOptionWizardPage;
  ShellKeys: array of String;

procedure AddShellChoice(const LabelText, Key: String);
var
  Index: Integer;
begin
  Index := GetArrayLength(ShellKeys);
  SetArrayLength(ShellKeys, Index + 1);
  ShellKeys[Index] := Key;
  ShellPage.Add(LabelText);
end;

procedure InitializeWizard;
var
  Detected, DefaultIndex: Integer;
  HasConfig: Boolean;
begin
  if WizardSilent then
    Exit;

  ExtractTemporaryFile('Still.exe');
  if not Exec(ExpandConstant('{tmp}\Still.exe'), '--installer-detect-shells', '',
              SW_HIDE, ewWaitUntilTerminated, Detected) or
     ((Detected and $FFFFFFF0) <> $100) or ((Detected and $F) = 0) then
  begin
    Log('Could not detect available shells.');
    Exit;
  end;

  ShellPage := CreateInputOptionPage(wpSelectTasks, 'Default shell',
    'Choose the shell Still Terminal opens by default.',
    'Shells detected on this computer:', True, False);
  HasConfig := FileExists(ExpandConstant('{localappdata}\Still Terminal\config.ini'));
  if HasConfig then
    AddShellChoice('Keep my current default', '');

  // The low four bits follow BuiltinShells in src/config.h.
  DefaultIndex := 0;
  if (Detected and 4) <> 0 then
  begin
    DefaultIndex := GetArrayLength(ShellKeys);
    AddShellChoice('Windows PowerShell', 'powershell');
  end;
  if (Detected and 8) <> 0 then
    AddShellChoice('PowerShell 7', 'pwsh');
  if (Detected and 2) <> 0 then
    AddShellChoice('Command Prompt', 'cmd');
  if (Detected and 1) <> 0 then
    AddShellChoice('Git Bash', 'bash');
  if HasConfig then
    DefaultIndex := 0;
  ShellPage.SelectedValueIndex := DefaultIndex;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Key: String;
  ResultCode: Integer;
begin
  if (CurStep <> ssPostInstall) or (ShellPage = nil) then
    Exit;
  Key := ShellKeys[ShellPage.SelectedValueIndex];
  if Key = '' then
    Exit;
  if not Exec(ExpandConstant('{app}\Still.exe'), '--installer-default-shell ' + Key, '',
              SW_HIDE, ewWaitUntilTerminated, ResultCode) or (ResultCode <> 0) then
  begin
    Log('Could not save the default shell: ' + Key);
    SuppressibleMsgBox('Still Terminal was installed, but Setup could not save the selected default shell.',
      mbError, MB_OK, IDOK);
  end;
end;
