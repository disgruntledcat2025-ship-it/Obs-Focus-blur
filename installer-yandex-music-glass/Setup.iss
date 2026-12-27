#define MyAppName "Yandex Music Glass Player"
#define MyAppVersion "0.3.4"
#define MyAppPublisher "Nikita"

[Setup]
AppId=YandexMusicGlass.OBSStudio.Plugin
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
VersionInfoVersion=0.3.4.0
VersionInfoProductName=Yandex Music Glass Player for OBS
VersionInfoDescription=Apple-style Liquid Glass Yandex Music player with live audio waveform for OBS Studio
DefaultDirName={autopf}\obs-studio
DisableProgramGroupPage=yes
Uninstallable=no
PrivilegesRequired=admin
ArchitecturesAllowed=x64
ArchitecturesInstallIn64BitMode=x64
OutputDir=..\out
OutputBaseFilename=YandexMusicGlass-Setup
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
WizardSizePercent=100
SetupLogging=yes
CloseApplications=no
RestartIfNeededByRun=no
ChangesEnvironment=no

[Languages]
Name: "russian"; MessagesFile: "compiler:Languages\Russian.isl"

[Messages]
russian.WelcomeLabel2=Этот мастер установит интерактивный Yandex Music Glass Player для OBS Studio.%n%nПеред установкой полностью закрой OBS Studio.%n%nПлагин читает медиаданные из Windows Media Session, не запрашивает пароль Яндекс ID и добавляется как интерактивный источник сцены.
russian.FinishedHeadingLabel=Yandex Music Glass Player установлен
russian.FinishedLabel=Установка завершена.%n%nДобавь источник Yandex Music Glass Player прямо в свою обычную сцену OBS.%n%nВ свойствах источника нажми «Обновить список медиаплееров» и выбери Яндекс Музыку или браузер. Выбор отдельной фоновой сцены теперь необязателен.

[Code]
var
  ObsDirPage: TInputDirWizardPage;
  InstallModePage: TInputOptionWizardPage;
  BackupDir: String;

function IsValidObsDir(const Path: String): Boolean;
var
  P: String;
begin
  P := AddBackslash(Path);
  Result :=
    FileExists(P + 'obs64.exe') or
    FileExists(P + 'bin\64bit\obs64.exe') or
    FileExists(P + 'bin\obs64.exe');
end;

function GetDefaultObsDir: String;
var
  P: String;
begin
  P := 'C:\Soft\Obs\obs-studio';
  if IsValidObsDir(P) then
  begin
    Result := P;
    exit;
  end;

  P := ExpandConstant('{autopf}\obs-studio');
  if IsValidObsDir(P) then
  begin
    Result := P;
    exit;
  end;

  Result := 'C:\Soft\Obs\obs-studio';
end;

function IsPortableObsDir(const Path: String): Boolean;
var
  P: String;
begin
  P := AddBackslash(Path);
  Result :=
    FileExists(P + 'portable_mode') or
    FileExists(P + 'portable_mode.txt') or
    DirExists(P + 'portable_mode') or
    DirExists(P + 'config\obs-studio');
end;

function GetPluginDestDir(Param: String): String;
var
  ObsPath: String;
begin
  ObsPath := RemoveBackslashUnlessRoot(ObsDirPage.Values[0]);
  if InstallModePage.SelectedValueIndex = 1 then
    Result := AddBackslash(ObsPath) + 'plugins\yandex-music-glass'
  else
    Result := AddBackslash(ExpandConstant('{commonappdata}')) + 'obs-studio\plugins\yandex-music-glass';
end;

procedure InitializeWizard;
var
  DefaultPath: String;
begin
  ObsDirPage := CreateInputDirPage(
    wpWelcome,
    'Выбор папки OBS Studio',
    'Укажи, где находится OBS Studio',
    'Выбери корневую папку OBS Studio. В ней должен находиться obs64.exe или bin\64bit\obs64.exe:',
    True,
    ''
  );
  DefaultPath := GetDefaultObsDir;
  ObsDirPage.Add('Папка OBS Studio:');
  ObsDirPage.Values[0] := DefaultPath;

  InstallModePage := CreateInputOptionPage(
    ObsDirPage.ID,
    'Тип установки OBS',
    'Выбери режим запуска OBS Studio',
    'Обычная OBS загружает плагины из общей папки Windows. Portable OBS загружает плагины из своей папки:',
    True,
    False
  );
  InstallModePage.Add('Обычная установка OBS (рекомендуется)');
  InstallModePage.Add('Portable Mode (установить внутрь папки OBS)');
  InstallModePage.SelectedValueIndex := 0;
  if IsPortableObsDir(DefaultPath) then
    InstallModePage.SelectedValueIndex := 1;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
var
  ObsPath: String;
begin
  Result := True;
  if CurPageID = ObsDirPage.ID then
  begin
    ObsPath := RemoveBackslashUnlessRoot(Trim(ObsDirPage.Values[0]));
    if not DirExists(ObsPath) then
    begin
      MsgBox('Указанная папка не существует. Выбери существующую папку OBS Studio.', mbError, MB_OK);
      Result := False;
      exit;
    end;

    if not IsValidObsDir(ObsPath) then
    begin
      MsgBox(
        'В выбранной папке не найден obs64.exe.' + #13#10 + #13#10 +
        'Выбери корневую папку OBS Studio, где находится obs64.exe или bin\64bit\obs64.exe.',
        mbError,
        MB_OK
      );
      Result := False;
      exit;
    end;

    if IsPortableObsDir(ObsPath) then
      InstallModePage.SelectedValueIndex := 1;
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  DestDir: String;
begin
  if CurStep = ssInstall then
  begin
    DestDir := GetPluginDestDir('');
    if DirExists(DestDir) then
    begin
      BackupDir := DestDir + '.backup-' + GetDateTimeString('yyyymmddhhnnss', '-', '-');
      if not RenameFile(DestDir, BackupDir) then
      begin
        MsgBox(
          'Не удалось сохранить предыдущую версию плагина в резервную копию:' + #13#10 +
          DestDir + #13#10 + #13#10 +
          'Проверь, что OBS закрыт и папка не занята другой программой.',
          mbError,
          MB_OK
        );
        Abort;
      end;
    end;
  end;
end;

[Files]
Source: "payload\yandex-music-glass.dll"; DestDir: "{code:GetPluginDestDir}"; Flags: ignoreversion
Source: "payload\data\*"; DestDir: "{code:GetPluginDestDir}\data"; Flags: ignoreversion recursesubdirs createallsubdirs
