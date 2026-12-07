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
VersionInfoProductTextVersion={#PortableSha256}

[Files]
Source: "{#PayloadDir}\Still.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\ghostty-vt.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\conpty.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\OpenConsole.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\config.ini.example"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\still-integration.bash"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\still-integration.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\THIRD-PARTY-LICENSES.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\README.zh-CN.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\docs\user-guide.md"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "{#PayloadDir}\docs\user-guide.zh-CN.md"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "{#PayloadDir}\docs\still-terminal.jpg"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "{#PayloadDir}\docs\pane-search.jpg"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "{#PayloadDir}\docs\paste-review.jpg"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "{#PayloadDir}\docs\installer-preferences.jpg"; DestDir: "{app}\docs"; Flags: ignoreversion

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
  ShortcutPage: TInputOptionWizardPage;
  PersonalizationPage: TWizardPage;
  FontSize: TNewComboBox;
  FontPreview: TNewStaticText;
  FolderDisplay: TNewEdit;
  ClearFolder: TNewButton;
  FirstFontIndex: Integer;
  StartingFolder, DefaultFolderText: String;

const
  FirstFontSize = 12;
  FontSizeStep = 2;

procedure AddShellChoice(const LabelText, Key: String);
var
  Index: Integer;
begin
  Index := GetArrayLength(ShellKeys);
  SetArrayLength(ShellKeys, Index + 1);
  ShellKeys[Index] := Key;
  ShellPage.Add(LabelText);
end;

function CreateShellPage(HasConfig: Boolean): Integer;
var
  Detected, DefaultIndex: Integer;
begin
  Result := wpSelectTasks;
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
  Result := ShellPage.ID;
end;

function SelectedFontPoints: Integer;
begin
  Result := 0;
  if FontSize.ItemIndex >= FirstFontIndex then
    Result := FirstFontSize + (FontSize.ItemIndex - FirstFontIndex) * FontSizeStep;
end;

procedure UpdateFontPreview(Sender: TObject);
var
  Points: Integer;
begin
  Points := SelectedFontPoints;
  FontPreview.Visible := Points > 0;
  if FontPreview.Visible then
    FontPreview.Font.Size := Points;
end;

procedure UpdateFolderDisplay;
begin
  ClearFolder.Enabled := StartingFolder <> '';
  if ClearFolder.Enabled then
    FolderDisplay.Text := StartingFolder
  else
    FolderDisplay.Text := DefaultFolderText;
end;

procedure BrowseStartingFolder(Sender: TObject);
var
  Folder: String;
begin
  Folder := StartingFolder;
  if Folder = '' then
    Folder := GetEnv('USERPROFILE');
  if BrowseForFolder('Choose the folder Still opens by default.', Folder, False) then
  begin
    StartingFolder := Folder;
    UpdateFolderDisplay;
  end;
end;

procedure ClearStartingFolder(Sender: TObject);
begin
  StartingFolder := '';
  UpdateFolderDisplay;
end;

procedure CreatePersonalizationPage(HasConfig: Boolean);
var
  FontLabel, FolderLabel: TNewStaticText;
  BrowseFolder: TNewButton;
begin
  PersonalizationPage := CreateCustomPage(ShortcutPage.ID, 'Personalize Still Terminal',
    'Optional settings for the terminal font size and starting folder.');

  FontPreview := TNewStaticText.Create(PersonalizationPage);
  FontPreview.Parent := PersonalizationPage.Surface;
  FontPreview.Top := ScaleY(56);
  FontPreview.Font.Name := 'Consolas';
  FontPreview.Caption := 'PS C:\Projects> git status';

  FontSize := TNewComboBox.Create(PersonalizationPage);
  FontSize.Parent := PersonalizationPage.Surface;
  FontSize.Top := ScaleY(22);
  FontSize.Width := ScaleX(180);
  FontSize.Style := csDropDownList;
  if HasConfig then
  begin
    FontSize.Items.Add('Keep my current font size');
    FirstFontIndex := 1;
    FontSize.Items.Add('12 pt');
  end
  else
    FontSize.Items.Add('12 pt (default)');
  FontSize.Items.Add('14 pt');
  FontSize.Items.Add('16 pt');
  FontSize.ItemIndex := 0;

  FontLabel := TNewStaticText.Create(PersonalizationPage);
  FontLabel.Parent := PersonalizationPage.Surface;
  FontLabel.Caption := 'Terminal font size';
  FontSize.OnChange := @UpdateFontPreview;
  UpdateFontPreview(nil);

  FolderDisplay := TNewEdit.Create(PersonalizationPage);
  FolderDisplay.Parent := PersonalizationPage.Surface;
  FolderDisplay.Top := ScaleY(127);
  FolderDisplay.Width := PersonalizationPage.SurfaceWidth - ScaleX(158);
  FolderDisplay.ReadOnly := True;
  FolderLabel := TNewStaticText.Create(PersonalizationPage);
  FolderLabel.Parent := PersonalizationPage.Surface;
  FolderLabel.Top := ScaleY(105);
  FolderLabel.Caption := 'Default starting folder';

  BrowseFolder := TNewButton.Create(PersonalizationPage);
  BrowseFolder.Parent := PersonalizationPage.Surface;
  BrowseFolder.SetBounds(PersonalizationPage.SurfaceWidth - ScaleX(150), ScaleY(126), ScaleX(76), ScaleY(24));
  BrowseFolder.Caption := '&Browse...';
  BrowseFolder.OnClick := @BrowseStartingFolder;
  ClearFolder := TNewButton.Create(PersonalizationPage);
  ClearFolder.Parent := PersonalizationPage.Surface;
  ClearFolder.SetBounds(PersonalizationPage.SurfaceWidth - ScaleX(68), ScaleY(126), ScaleX(68), ScaleY(24));
  ClearFolder.Caption := '&Clear';
  ClearFolder.OnClick := @ClearStartingFolder;
  if HasConfig then
    DefaultFolderText := 'Keep my current folder'
  else
    DefaultFolderText := 'Use my home folder';
  UpdateFolderDisplay;
end;

procedure InitializeWizard;
var
  PreviousPage: Integer;
  HasConfig: Boolean;
  ShortcutDescription: String;
begin
  if WizardSilent then
    Exit;
  HasConfig := FileExists(ExpandConstant('{localappdata}\Still Terminal\config.ini'));
  PreviousPage := CreateShellPage(HasConfig);
  ShortcutDescription := 'You can change this later in config.ini.';
  if HasConfig then
    ShortcutDescription := ShortcutDescription + ' Custom bindings still take priority.';
  ShortcutPage := CreateInputOptionPage(PreviousPage, 'Keyboard shortcuts',
    'Choose a shortcut preset for Still Terminal.', ShortcutDescription, True, False);
  ShortcutPage.Add('Still default (Left Alt+T for a new tab, Left Alt+V to paste)');
  ShortcutPage.Add('Windows style (Ctrl+Tab to switch tabs, Ctrl+Shift+V to paste)');
  ShortcutPage.Add('Terminal apps first (leaves Ctrl+Tab and Alt+letters to apps)');
  if HasConfig then
    ShortcutPage.SelectedValueIndex := ShortcutPage.Add('Keep my current shortcuts')
  else
    ShortcutPage.SelectedValueIndex := 0;
  CreatePersonalizationPage(HasConfig);
end;

function ApplyPreference(const Arguments, Description: String): Boolean;
var
  ResultCode: Integer;
begin
  Result := Exec(ExpandConstant('{app}\Still.exe'), Arguments, '',
    SW_HIDE, ewWaitUntilTerminated, ResultCode) and (ResultCode = 0);
  if not Result then
    Log('Could not save ' + Description + '.');
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Key, Failed: String;
  Points: Integer;
begin
  if (CurStep <> ssPostInstall) or WizardSilent then
    Exit;
  if ShellPage <> nil then
  begin
    Key := ShellKeys[ShellPage.SelectedValueIndex];
    if Key <> '' then
      if not ApplyPreference('--installer-default-shell ' + Key, 'the default shell') then
        Failed := Failed + #13#10 + 'Default shell';
  end;

  Key := '';
  case ShortcutPage.SelectedValueIndex of
    0: Key := 'mac';
    1: Key := 'windows';
    2: Key := 'tui';
  end;
  if Key <> '' then
    if not ApplyPreference('--installer-preference shortcut-style ' + Key, 'the shortcut preset') then
      Failed := Failed + #13#10 + 'Shortcut preset';
  Points := SelectedFontPoints;
  if Points > 0 then
    if not ApplyPreference('--installer-preference font-size ' + IntToStr(Points), 'the font size') then
      Failed := Failed + #13#10 + 'Font size';
  if StartingFolder <> '' then
    if not ApplyPreference('--installer-preference directory ' + StartingFolder, 'the starting folder') then
      Failed := Failed + #13#10 + 'Starting folder';

  if Failed <> '' then
    SuppressibleMsgBox('Still Terminal was installed, but Setup could not save these settings:' + Failed,
      mbError, MB_OK, IDOK);
end;
