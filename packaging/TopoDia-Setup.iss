; TopoDia Installer Script (Inno Setup 6)
; Supports side-by-side installation of Free and Support editions.

#ifndef Edition
  #define Edition "Free"
#endif

#ifndef AppVersion
  #define AppVersion "beta-1.1.0-pre12"
#endif

#ifndef RepoRoot
  #define RepoRoot ".."
#endif

#ifndef StageDir
  #define StageDir RepoRoot + "\build-release\stage-" + LowerCase(Edition)
#endif

#ifndef OutputDir
  #define OutputDir RepoRoot + "\build-release\output"
#endif

#if Edition == "Support"
  #define MyAppId "{{B83F1C52-9D4A-4E71-8C26-4F9A2E5D31B2}"
  #define MyAppName "TopoDia Support"
  #define MyDefaultDirName "{autopf}\TopoDia Support"
  #define MyDefaultGroupName "TopoDia Support"
  #define MyOutputBaseFilename "TopoDia-" + AppVersion + "-Support-Setup"
  #define MyUninstallDisplayName "TopoDia Support " + AppVersion
  #define MyShortcutName "TopoDia Support"
  #define MyUninstallShortcutName "卸载 TopoDia Support"
  #define MySetupIconFile RepoRoot + "\assets\topodia.ico"
#else
  #define MyAppId "{{7A4E9D21-3C8B-4F6E-9A15-6E2D8C4B10A1}"
  #define MyAppName "TopoDia"
  #define MyDefaultDirName "{autopf}\TopoDia"
  #define MyDefaultGroupName "TopoDia"
  #define MyOutputBaseFilename "TopoDia-" + AppVersion + "-Free-Setup"
  #define MyUninstallDisplayName "TopoDia " + AppVersion + " (Free)"
  #define MyShortcutName "TopoDia"
  #define MyUninstallShortcutName "卸载 TopoDia"
  #define MySetupIconFile RepoRoot + "\assets\topodia-free.ico"
#endif

[Setup]
AppId={#MyAppId}
AppName={#MyAppName}
AppVersion={#AppVersion}
AppPublisher=TopoDia
DefaultDirName={#MyDefaultDirName}
DefaultGroupName={#MyDefaultGroupName}
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
OutputDir={#OutputDir}
OutputBaseFilename={#MyOutputBaseFilename}
SetupIconFile={#MySetupIconFile}
UninstallDisplayIcon={app}\TopoDia.exe
UninstallDisplayName={#MyUninstallDisplayName}
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
ChangesAssociations=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式 (Create a desktop shortcut)"; GroupDescription: "附加任务:"; Flags: checkedonce
Name: "assoctdproj"; Description: "关联 .tdproj 工程文件 (Associate .tdproj project files)"; GroupDescription: "附加任务:"; Flags: checkedonce

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\{#MyShortcutName}"; Filename: "{app}\TopoDia.exe"
Name: "{group}\开源许可说明"; Filename: "{app}\licenses\THIRD_PARTY_NOTICES.txt"
Name: "{group}\{#MyUninstallShortcutName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyShortcutName}"; Filename: "{app}\TopoDia.exe"; Tasks: desktopicon

[Registry]
Root: HKA; Subkey: "Software\Classes\.tdproj"; ValueType: string; ValueName: ""; ValueData: "TopoDia.Project"; Flags: uninsdeletevalue; Tasks: assoctdproj
Root: HKA; Subkey: "Software\Classes\TopoDia.Project"; ValueType: string; ValueName: ""; ValueData: "TopoDia 铁路线网工程文件"; Flags: uninsdeletekey; Tasks: assoctdproj
Root: HKA; Subkey: "Software\Classes\TopoDia.Project\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\TopoDia.exe,0"; Tasks: assoctdproj
Root: HKA; Subkey: "Software\Classes\TopoDia.Project\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\TopoDia.exe"" ""%1"""; Tasks: assoctdproj

[Run]
Filename: "{app}\TopoDia.exe"; Description: "启动 {#MyAppName} (Launch {#MyAppName})"; Flags: nowait postinstall skipifsilent
