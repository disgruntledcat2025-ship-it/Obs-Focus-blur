#define MyAppName "FocusBlur"
#define MyAppVersion "51"
#define MyAppPublisher "FocusBlur"

[Setup]
AppId=FocusBlur.GestureStrictV51
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
VersionInfoVersion=51.0.0.0
VersionInfoProductName=FocusBlur OBS Plugin
VersionInfoDescription=FocusBlur graphical installer, strict gesture build 51
DefaultDirName={autopf}\obs-studio
DisableProgramGroupPage=yes
Uninstallable=no
PrivilegesRequired=admin
ArchitecturesAllowed=x64
ArchitecturesInstallIn64BitMode=x64
OutputDir=..\out
OutputBaseFilename=FocusBlur-Setup-v51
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
russian.WelcomeLabel2=Этот мастер установит FocusBlur для OBS Studio (рабочая версия 51).%n%nПеред установкой полностью закрой OBS Studio.%n%nНажми «Далее», чтобы выбрать папку OBS.
russian.FinishedHeadingLabel=FocusBlur успешно установлен
russian.FinishedLabel=Установка завершена.%n%nОткрой OBS Studio, выбери источник камеры → Фильтры → «+» и добавь FocusBlur — размытие фона.

[Code]
var
  ObsDirPage: TInputDirWizardPage;
  InstallModePage: TInputOptionWizardPage;
  BackupDir: String;

function GetDefaultObsDir: String;
var
  P: String;
begin
  P := 'C:\Soft\Obs\obs-studio';
  if FileExists(AddBackslash(P) + 'obs64.exe') or
     FileExists(AddBackslash(P) + 'bin\64bit\obs64.exe') then
  begin
    Result := P;
    exit;
  end;

  P := ExpandConstant('{autopf}\obs-studio');
  if FileExists(AddBackslash(P) + 'obs64.exe') or
     FileExists(AddBackslash(P) + 'bin\64bit\obs64.exe') then
  begin
    Result := P;
    exit;
  end;

  Result := P;
end;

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

function IsPortableObsDir(const Path: String): Boolean;
var
  P: String;
begin
  P := AddBackslash(Path);
  Result :=
    FileExists(P + 'portable_mode') or
    DirExists(P + 'portable_mode') or
    DirExists(P + 'config\obs-studio');
end;

function GetPluginDestDir(Param: String): String;
var
  ObsPath: String;
begin
  ObsPath := RemoveBackslashUnlessRoot(ObsDirPage.Values[0]);
  if InstallModePage.SelectedValueIndex = 1 then
    Result := AddBackslash(ObsPath) + 'plugins\focusblur'
  else
    Result := AddBackslash(ExpandConstant('{commonappdata}')) + 'obs-studio\plugins\focusblur';
end;

procedure InitializeWizard;
var
  DefaultPath: String;
begin
  ObsDirPage := CreateInputDirPage(
    wpWelcome,
    'Выбор папки OBS Studio',
    'Укажи, где находится OBS Studio',
    'Выбери основную папку OBS Studio. В ней должен находиться obs64.exe или папка bin\64bit с этим файлом:',
    True,
    ''
  );
  DefaultPath := GetDefaultObsDir;
  ObsDirPage.Add('Папка OBS Studio:');
  ObsDirPage.Values[0] := DefaultPath;

  InstallModePage := CreateInputOptionPage(
    ObsDirPage.ID,
    'Тип установки',
    'Выбери тип своей копии OBS',
    'Обычная OBS использует общую папку плагинов Windows. Портативная OBS хранит плагины внутри своей папки:',
    True,
    False
  );
  InstallModePage.Add('Обычная установка OBS (рекомендуется)');
  InstallModePage.Add('Портативная OBS (установить внутрь выбранной папки)');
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
          'Не удалось сохранить предыдущую версию FocusBlur в резервную копию:' + #13#10 +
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
Source: "..\payload\focusblur.dll"; DestDir: "{code:GetPluginDestDir}"; Flags: ignoreversion
Source: "..\payload\onnxruntime.dll"; DestDir: "{code:GetPluginDestDir}"; Flags: ignoreversion
Source: "..\payload\onnxruntime_providers_shared.dll"; DestDir: "{code:GetPluginDestDir}"; Flags: ignoreversion
Source: "..\payload\DirectML.dll"; DestDir: "{code:GetPluginDestDir}"; Flags: ignoreversion
Source: "..\payload\opencv_world4140.dll"; DestDir: "{code:GetPluginDestDir}"; Flags: ignoreversion
Source: "..\payload\w32-pthreads.dll"; DestDir: "{code:GetPluginDestDir}"; Flags: ignoreversion
Source: "..\payload\data\*"; DestDir: "{code:GetPluginDestDir}\data"; Flags: ignoreversion recursesubdirs createallsubdirs
