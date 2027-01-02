#define FolderVerb "Software\Classes\Directory\shell\StillTerminal.OpenHere"
#define BackgroundVerb "Software\Classes\Directory\Background\shell\StillTerminal.OpenHere"
#define SetupId "F964EE3B-623A-49E3-B96C-89358BDA17A3"

[Setup]
AppId={{{#SetupId}}
AppName=Still Terminal
AppVersion={#StillVersion}
AppPublisher=Still Terminal contributors
AppPublisherURL=https://github.com/katzzy/Still
DefaultDirName={localappdata}\Programs\Still Terminal
DefaultGroupName=Still Terminal
DisableProgramGroupPage=yes
WizardStyle=modern
PrivilegesRequired=lowest
MinVersion=10.0.26100
#if StillArch == "arm64"
ArchitecturesAllowed=arm64
ArchitecturesInstallIn64BitMode=arm64
#else
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
#endif
UninstallDisplayIcon={app}\Still.exe
SetupIconFile=..\src\still.ico
LicenseFile={#PayloadDir}\LICENSE
Compression=lzma2
SolidCompression=yes
RestartApplications=no
ChangesAssociations=yes
VersionInfoVersion={#StillNumericVersion}.0
VersionInfoProductVersion={#StillNumericVersion}.0
VersionInfoProductTextVersion={#PortableSha256}

[Files]
Source: "..\src\fonts\JetBrainsMono-Regular.ttf"; Flags: dontcopy
#include PayloadFiles
#ifdef IdentityDir
Source: "{#IdentityDir}\Still.Identity.msix"; DestDir: "{app}"; Tasks: explorercontext; Flags: ignoreversion
Source: "{#IdentityDir}\StillExplorer.dll"; DestDir: "{app}"; Tasks: explorercontext; Flags: ignoreversion
Source: "{#IdentityDir}\StillIdentity.exe"; DestDir: "{app}"; Tasks: explorercontext; Flags: ignoreversion
#endif

[InstallDelete]
Type: files; Name: "{app}\config.ini.example"; Check: IsOriginalIniExample
Type: files; Name: "{app}\Still.Identity.msix"
Type: files; Name: "{app}\StillExplorer.dll"
Type: files; Name: "{app}\StillIdentity.exe"
Type: files; Name: "{app}\show-image.ps1"
Type: files; Name: "{app}\licenses\maple-mono\OFL.txt"
Type: dirifempty; Name: "{app}\licenses\maple-mono"
Type: files; Name: "{autodesktop}\Still Terminal.lnk"; Tasks: not desktopicon; Check: OwnsDesktopShortcut

[Messages]
WizardSelectTasks=Installation options
SelectTasksDesc=Choose how Still Terminal integrates with Windows.
SelectTasksLabel2=Choose the shortcuts and File Explorer integration to install.
ReadyMemoTasks=Windows integration:

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "Windows integration:"; Flags: unchecked
Name: "explorercontext"; Description: "Add Open Still here to File Explorer"; GroupDescription: "Windows integration:"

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
Name: "{group}\Still Terminal"; Filename: "{app}\Still.exe"; WorkingDir: "{app}"; AppUserModelID: "Still.Terminal.Desktop"; AppUserModelToastActivatorCLSID: "1940E726-833F-4228-BC23-46C56C895B41"
Name: "{autodesktop}\Still Terminal"; Filename: "{app}\Still.exe"; WorkingDir: "{app}"; AppUserModelID: "Still.Terminal.Desktop"; Tasks: desktopicon

[Run]
Filename: "{app}\Still.exe"; Description: "{cm:LaunchProgram,Still Terminal}"; Flags: nowait postinstall skipifsilent

[Code]
const
  KeepValue = '-';
  KeepCaption = 'Keep current setting';
  DefaultHome = '%USERPROFILE%';
  DefaultFontSize = 12;
  // Match MinFontPoints and MaxFontPoints in src/config.h.
  MinFontSize = 8;
  MaxFontSize = 36;
  FR_PRIVATE = $10;
  PowerShell7Bit = 8;

var
  PreferencesPage: TWizardPage;
  HasConfig: Boolean;
  ShellChoice, ShortcutChoice, FontSize, FolderChoice: TNewComboBox;
  ShellKeys: array of String;
  ShellNote, FontPreview: TNewStaticText;
  FolderPath: TNewEdit;
  BrowseFolder: TNewButton;
  HomeIndex: Integer;
  PreviewFontFile, PreviousInstallDir: String;

function InitializeSetup: Boolean;
begin
  RegQueryStringValue(HKCU,
    'Software\Microsoft\Windows\CurrentVersion\Uninstall\{{#SetupId}}_is1',
    'InstallLocation', PreviousInstallDir);
  Result := True;
end;

function IsOriginalIniExample: Boolean;
var
  Path, Digest: String;
begin
  Result := False;
  if (PreviousInstallDir = '') or
     (CompareText(AddBackslash(PreviousInstallDir), ExpandConstant('{app}\')) <> 0) then Exit;
  Path := ExpandConstant('{app}\config.ini.example');
  if not FileExists(Path) then Exit;
  try
    // The shipped example at 016b2de, with LF or CRLF. Preserve edited copies.
    Digest := Uppercase(GetSHA256OfFile(Path));
    Result := (Digest = '6A9F7DAB198C5DB5FD1D548FF95840B3C032CC18E3125AA09725339F5360476C') or
              (Digest = 'B3C66877D63C3E12E9F0DA43AB9F502CAE3AED8B30002A5AC9DA9A77C623F41F');
  except
    Log('Could not identify the previous INI example. Leaving it in place.');
  end;
end;

function OwnsDesktopShortcut: Boolean;
var
  ShortcutPath: String;
  Shell, Shortcut: Variant;
begin
  Result := False;
  ShortcutPath := ExpandConstant('{autodesktop}\Still Terminal.lnk');
  if (PreviousInstallDir = '') or not FileExists(ShortcutPath) then
    Exit;
  try
    Shell := CreateOleObject('WScript.Shell');
    Shortcut := Shell.CreateShortcut(ShortcutPath);
    Result := CompareText(Shortcut.TargetPath, AddBackslash(PreviousInstallDir) + 'Still.exe') = 0;
  except
    Log('Could not check the existing desktop shortcut.');
  end;
end;

function AddFontResourceEx(const FileName: String; Flags, Reserved: LongWord): Integer;
  external 'AddFontResourceExW@gdi32.dll stdcall';

function RemoveFontResourceEx(const FileName: String; Flags, Reserved: LongWord): Boolean;
  external 'RemoveFontResourceExW@gdi32.dll stdcall';

procedure DeinitializeSetup;
begin
  if PreviewFontFile <> '' then
    RemoveFontResourceEx(PreviewFontFile, FR_PRIVATE, 0);
end;

procedure AddShellChoice(const Caption, Key: String);
var
  Index: Integer;
begin
  Index := ShellChoice.Items.Add(Caption);
  SetArrayLength(ShellKeys, Index + 1);
  ShellKeys[Index] := Key;
end;

function DetectShells(const FileName: String): Integer;
var
  Detected: Integer;
begin
  Result := 0;
  if not Exec(FileName, '--installer-detect-shells', '', SW_HIDE, ewWaitUntilTerminated, Detected) then
    Log('Could not start shell detection: ' + SysErrorMessage(Detected))
  else if (Detected < $101) or (Detected > $10F) then
    Log('Shell detection returned no choices or failed (exit code ' + IntToStr(Detected) + ').')
  else
    Result := Detected and $F;
end;

procedure LoadShellChoices;
var
  Detected: Integer;
begin
  if HasConfig then
    AddShellChoice(KeepCaption, KeepValue);

  ExtractTemporaryFile('Still.exe');
  Detected := DetectShells(ExpandConstant('{tmp}\Still.exe'));
  if Detected = 0 then
  begin
    if not HasConfig then
      AddShellChoice('Use Still default', KeepValue);
    ShellChoice.Enabled := False;
  end
  else
  begin
    // The low four bits follow BuiltinShells in src/config.h.
    if (Detected and PowerShell7Bit) <> 0 then
      AddShellChoice('PowerShell 7', 'pwsh');
    if (Detected and 4) <> 0 then
      AddShellChoice('Windows PowerShell', 'powershell');
    if (Detected and 2) <> 0 then
      AddShellChoice('Command Prompt', 'cmd');
    if (Detected and 1) <> 0 then
      AddShellChoice('Git Bash', 'bash');
  end;
  ShellChoice.ItemIndex := 0;
end;

function AddLabel(const Caption: String; Left, Top: Integer): TNewStaticText;
begin
  Result := TNewStaticText.Create(PreferencesPage);
  Result.Parent := PreferencesPage.Surface;
  Result.Left := Left;
  Result.Top := Top;
  Result.Caption := Caption;
end;

function AddChoice(const Caption: String; Top: Integer; Editable: Boolean): TNewComboBox;
begin
  Result := TNewComboBox.Create(PreferencesPage);
  Result.Parent := PreferencesPage.Surface;
  Result.Left := ScaleX(116);
  Result.Top := ScaleY(Top);
  Result.Width := PreferencesPage.SurfaceWidth - Result.Left;
  if Editable then
    Result.Style := csDropDown
  else
    Result.Style := csDropDownList;
  AddLabel(Caption, 0, Result.Top + ScaleY(4)).FocusControl := Result;
end;

function KeepsFont: Boolean;
begin
  Result := HasConfig and (Trim(FontSize.Text) = KeepCaption);
end;

function SelectedFontPoints: Integer;
begin
  Result := StrToIntDef(Trim(FontSize.Text), 0);
end;

procedure UpdateFontPreview(Sender: TObject);
var
  Points: Integer;
begin
  Points := SelectedFontPoints;
  FontPreview.Visible := (Points >= MinFontSize) and (Points <= MaxFontSize);
  if FontPreview.Visible then
    FontPreview.Font.Size := Points;
end;

procedure UpdateShellNote(Sender: TObject);
begin
  ShellNote.Visible := HasConfig and (ShellKeys[ShellChoice.ItemIndex] <> KeepValue);
end;

procedure UpdateFolderChoice(Sender: TObject);
begin
  FolderPath.Enabled := FolderChoice.ItemIndex > HomeIndex;
  BrowseFolder.Enabled := FolderPath.Enabled;
end;

procedure BrowseStartingFolder(Sender: TObject);
var
  Folder: String;
begin
  Folder := Trim(FolderPath.Text);
  if not DirExists(Folder) then
    Folder := GetEnv('USERPROFILE');
  if BrowseForFolder('Choose the starting folder for Still Terminal.', Folder, False) then
    FolderPath.Text := Folder;
end;

procedure InitializeWizard;
var
  BrowseWidth: Integer;
begin
  HasConfig := FileExists(ExpandConstant('{localappdata}\Still\config.toml'));
  if WizardSilent then
    Exit;

  PreferencesPage := CreateCustomPage(wpSelectTasks, 'Terminal preferences',
    'Choose how Still Terminal starts. You can change these preferences in Settings.');
  ShellChoice := AddChoice('Default &shell:', 0, False);
  LoadShellChoices;
  ShellNote := AddLabel('Replaces any custom default profile.', ShellChoice.Left, ScaleY(25));
  ShellChoice.OnChange := @UpdateShellNote;
  UpdateShellNote(nil);

  ShortcutChoice := AddChoice('Shortcut &preset:', 47, False);
  if HasConfig then
    ShortcutChoice.Items.Add(KeepCaption);
  ShortcutChoice.Items.Add('Still (default)');
  ShortcutChoice.Items.Add('Windows style');
  ShortcutChoice.Items.Add('Terminal apps first');
  ShortcutChoice.ItemIndex := 0;

  FontSize := AddChoice('&Font size (pt):', 81, True);
  FontSize.Width := ScaleX(132);
  if HasConfig then
    FontSize.Items.Add(KeepCaption);
  FontSize.Items.Add(IntToStr(DefaultFontSize));
  FontSize.Items.Add('14');
  FontSize.Items.Add('16');
  FontSize.ItemIndex := 0;
  AddLabel(Format('Default: %d pt. Range: %d-%d pt.', [DefaultFontSize, MinFontSize, MaxFontSize]),
    FontSize.Left + FontSize.Width + ScaleX(10), ScaleY(85));
  FontPreview := AddLabel('PS> dir', FontSize.Left, ScaleY(108));
  FontPreview.Font.Name := 'Consolas';
  ExtractTemporaryFile('JetBrainsMono-Regular.ttf');
  PreviewFontFile := ExpandConstant('{tmp}\JetBrainsMono-Regular.ttf');
  if AddFontResourceEx(PreviewFontFile, FR_PRIVATE, 0) > 0 then
    FontPreview.Font.Name := 'JetBrains Mono'
  else
    PreviewFontFile := '';
  FontSize.OnChange := @UpdateFontPreview;
  UpdateFontPreview(nil);

  FolderChoice := AddChoice('Starting fol&der:', 169, False);
  if HasConfig then
    FolderChoice.Items.Add(KeepCaption);
  HomeIndex := FolderChoice.Items.Add('Home folder (default)');
  FolderChoice.Items.Add('Choose a folder');
  FolderChoice.ItemIndex := 0;

  FolderPath := TNewEdit.Create(PreferencesPage);
  FolderPath.Parent := PreferencesPage.Surface;
  FolderPath.Left := FolderChoice.Left;
  FolderPath.Top := ScaleY(201);
  AddLabel('Folder pat&h:', 0, FolderPath.Top + ScaleY(4)).FocusControl := FolderPath;

  BrowseFolder := TNewButton.Create(PreferencesPage);
  BrowseFolder.Parent := PreferencesPage.Surface;
  BrowseFolder.Caption := '&Browse...';
  BrowseWidth := WizardForm.CalculateButtonWidth([BrowseFolder.Caption]);
  BrowseFolder.SetBounds(PreferencesPage.SurfaceWidth - BrowseWidth, FolderPath.Top - ScaleY(1),
    BrowseWidth, FolderPath.Height + ScaleY(2));
  BrowseFolder.OnClick := @BrowseStartingFolder;
  FolderPath.Width := BrowseFolder.Left - FolderPath.Left - ScaleX(8);
  FolderChoice.OnChange := @UpdateFolderChoice;
  UpdateFolderChoice(nil);
end;

function NextButtonClick(CurPageID: Integer): Boolean;
var
  Points: Integer;
  Folder: String;
begin
  Result := True;
  if WizardSilent then
    Exit;
  if CurPageID <> PreferencesPage.ID then
    Exit;

  Points := SelectedFontPoints;
  if not KeepsFont and ((Points < MinFontSize) or (Points > MaxFontSize)) then
  begin
    SuppressibleMsgBox(Format('Enter a whole-number font size from %d to %d pt.', [MinFontSize, MaxFontSize]),
      mbError, MB_OK, IDOK);
    WizardForm.ActiveControl := FontSize;
    Result := False;
  end
  else if FolderPath.Enabled then
  begin
    Folder := Trim(FolderPath.Text);
    if (Folder = '') or (ExtractFileDrive(Folder) = '') or
       ((Copy(Folder, 2, 1) = ':') and (Copy(Folder, 3, 1) <> '\') and (Copy(Folder, 3, 1) <> '/')) or
       not DirExists(Folder) then
    begin
      SuppressibleMsgBox('Enter or browse to an existing full folder path.', mbError, MB_OK, IDOK);
      WizardForm.ActiveControl := FolderPath;
      Result := False;
    end;
  end;
end;

function UpdateReadyMemo(Space, NewLine, MemoUserInfo, MemoDirInfo, MemoTypeInfo,
  MemoComponentsInfo, MemoGroupInfo, MemoTasksInfo: String): String;
var
  FontText, FolderText: String;
begin
  Result := MemoDirInfo;
  if MemoTasksInfo <> '' then
    Result := Result + NewLine + NewLine + MemoTasksInfo;
  if WizardSilent then
    Exit;

  FontText := KeepCaption;
  if not KeepsFont then
    FontText := IntToStr(SelectedFontPoints) + ' pt';
  FolderText := FolderChoice.Items[FolderChoice.ItemIndex];
  if FolderPath.Enabled then
    FolderText := Trim(FolderPath.Text);
  Result := Result + NewLine + NewLine + 'Terminal preferences:' + NewLine +
    Space + 'Default shell: ' + ShellChoice.Items[ShellChoice.ItemIndex] + NewLine +
    Space + 'Shortcut preset: ' + ShortcutChoice.Items[ShortcutChoice.ItemIndex] + NewLine +
    Space + 'Font size: ' + FontText + NewLine + Space + 'Starting folder: ' + FolderText;
end;

procedure ApplyPreferences(const ShellKey, ShortcutKey, Points, Folder: String);
var
  ResultCode: Integer;
begin
  if (ShellKey = KeepValue) and (ShortcutKey = KeepValue) and
     (Points = KeepValue) and (Folder = KeepValue) then
    Exit;
  if not Exec(ExpandConstant('{app}\Still.exe'),
      '--installer-preferences ' + ShellKey + ' ' + ShortcutKey + ' ' + Points + ' ' + Folder,
      '', SW_HIDE, ewWaitUntilTerminated, ResultCode) or (ResultCode <> 0) then
  begin
    Log('Could not save terminal preferences.');
    SuppressibleMsgBox('Still Terminal was installed, but Setup could not save the terminal preferences. ' +
      'You can set them in Still Terminal under Settings.', mbError, MB_OK, IDOK);
  end;
end;

procedure UpdateIdentity(const Directory, Action: String);
var
  Helper: String;
  ResultCode: Integer;
begin
  if Directory = '' then Exit;
  Helper := AddBackslash(Directory) + 'StillIdentity.exe';
  if not FileExists(Helper) then Exit;
  if not Exec(Helper, Action, Directory, SW_HIDE, ewWaitUntilTerminated, ResultCode) or (ResultCode <> 0) then
    Log('Optional package identity ' + Action + ' failed, code ' + IntToStr(ResultCode));
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  ResultCode: Integer;
begin
  if CurUninstallStep = usUninstall then
  begin
    if not Exec(ExpandConstant('{app}\Still.exe'), '--installer-remove-tasks', ExpandConstant('{app}'),
        SW_HIDE, ewWaitUntilTerminated, ResultCode) or (ResultCode <> 0) then
      Log('Could not remove Jump List tasks.');
    UpdateIdentity(ExpandConstant('{app}'), 'remove');
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  ShellKey, ShortcutKey, Points, Folder: String;
  ShortcutIndex: Integer;
begin
  if CurStep = ssInstall then
    UpdateIdentity(PreviousInstallDir, 'remove');
  if CurStep <> ssPostInstall then
    Exit;
#ifdef IdentityDir
  if WizardIsTaskSelected('explorercontext') then
    UpdateIdentity(ExpandConstant('{app}'), 'add');
#endif

  if WizardSilent then
  begin
    if not HasConfig and not FileExists(ExpandConstant('{localappdata}\Still\config.toml')) then
    begin
      if (DetectShells(ExpandConstant('{app}\Still.exe')) and PowerShell7Bit) <> 0 then
        ApplyPreferences('pwsh', KeepValue, KeepValue, KeepValue);
    end;
    Exit;
  end;

  ShellKey := ShellKeys[ShellChoice.ItemIndex];
  ShortcutKey := KeepValue;
  ShortcutIndex := ShortcutChoice.ItemIndex;
  if HasConfig then
    ShortcutIndex := ShortcutIndex - 1;
  case ShortcutIndex of
    0: ShortcutKey := 'mac';
    1: ShortcutKey := 'windows';
    2: ShortcutKey := 'tui';
  end;
  Points := KeepValue;
  if not KeepsFont then
    Points := IntToStr(SelectedFontPoints);
  Folder := KeepValue;
  if FolderChoice.ItemIndex = HomeIndex then
    Folder := DefaultHome
  else if FolderPath.Enabled then
    Folder := Trim(FolderPath.Text);

  // Leave a fresh configuration at Still's defaults unless a choice differs.
  if not HasConfig then
  begin
    if ShellKey = 'powershell' then ShellKey := KeepValue;
    if ShortcutKey = 'mac' then ShortcutKey := KeepValue;
    if Points = IntToStr(DefaultFontSize) then Points := KeepValue;
    if Folder = DefaultHome then Folder := KeepValue;
  end;

  ApplyPreferences(ShellKey, ShortcutKey, Points, Folder);
end;
