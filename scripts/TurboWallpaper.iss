[Setup]
AppId=TurboWallpaper
AppName=TurboWallpaper
AppVersion=0.4.0-rc.1
AppPublisher=subvenk
AppPublisherURL=https://github.com/subvenk/turbowallpaper
DefaultDirName={localappdata}\Programs\TurboWallpaper
DisableDirPage=yes
DisableProgramGroupPage=yes
UsePreviousAppDir=no
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.22000
WizardStyle=modern
SetupIconFile=..\assets\turbowallpaper.ico
UninstallDisplayIcon={app}\TurboWallpaper.App.exe
OutputDir=..\dist
OutputBaseFilename=TurboWallpaper-Setup-x64
ChangesEnvironment=yes
RestartApplications=no

[Files]
Source: "..\out\build\Release\TurboWallpaper.App.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\out\build\Release\turbowallpaper.exe"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{userprograms}\TurboWallpaper"; Filename: "{app}\TurboWallpaper.App.exe"; WorkingDir: "{app}"

[InstallDelete]
; Retire the old script entry points on upgrade.
Type: files; Name: "{app}\Install-TurboWallpaper.ps1"
Type: files; Name: "{app}\Uninstall-TurboWallpaper.ps1"

[Run]
Filename: "{app}\TurboWallpaper.App.exe"; Description: "Open TurboWallpaper"; Flags: postinstall nowait skipifsilent

[Code]
procedure CloseWallpaper;
var
  CLI: String;
  Code, I: Integer;
begin
  CLI := ExpandConstant('{app}\turbowallpaper.exe');
  if FileExists(CLI) and (FindWindowByClassName('TurboWallpaper.Controller') <> 0) then
  begin
    if Exec(CLI, 'exit', '', SW_HIDE, ewWaitUntilTerminated, Code) then
      for I := 1 to 50 do
      begin
        if FindWindowByClassName('TurboWallpaper.Controller') = 0 then Break;
        Sleep(100);
      end;
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  CloseWallpaper;
end;

procedure UpdatePath(Add: Boolean);
var
  Folder, Original, Updated, Remaining, Entry: String;
  Separator: Integer;
  Found, First: Boolean;
begin
  Folder := ExpandConstant('{app}');
  if RegValueExists(HKCU, 'Environment', 'Path') then
    if not RegQueryStringValue(HKCU, 'Environment', 'Path', Original) then
      RaiseException('Cannot read the user PATH.');

  Remaining := Original;
  First := True;
  Found := False;
  repeat
    Separator := Pos(';', Remaining);
    if Separator = 0 then Entry := Remaining
    else begin
      Entry := Copy(Remaining, 1, Separator - 1);
      Delete(Remaining, 1, Separator);
    end;
    if CompareText(RemoveBackslashUnlessRoot(Trim(Entry)), Folder) = 0 then
      Found := True
    else begin
      if not First then Updated := Updated + ';';
      Updated := Updated + Entry;
      First := False;
    end;
  until Separator = 0;

  if Add then begin
    if Found then Exit;
    Updated := Original;
    if Updated <> '' then Updated := Updated + ';';
    Updated := Updated + Folder;
  end;
  if Updated <> Original then
    if not RegWriteExpandStringValue(HKCU, 'Environment', 'Path', Updated) then
      RaiseException('Cannot update the user PATH.');
end;

procedure CurStepChanged(Step: TSetupStep);
begin
  if Step = ssPostInstall then UpdatePath(True);
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
var
  Command, Key: String;
begin
  if Step = usUninstall then begin
    CloseWallpaper;
    UpdatePath(False);
    Key := 'Software\Microsoft\Windows\CurrentVersion\Run';
    if RegQueryStringValue(HKCU, Key, 'TurboWallpaper', Command) then
      if CompareText(Command, ExpandConstant('"{app}\TurboWallpaper.App.exe" --startup')) = 0 then
        RegDeleteValue(HKCU, Key, 'TurboWallpaper');
  end;
end;
