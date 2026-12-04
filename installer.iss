#define MyAppName "GoodGit"
#define MyAppPublisher "VioletGiraffe"
#define MyAppExeName "gg.exe"
#define MyAppDllName "gg.dll"
#define LibDirName "lib"
#define VCRedistExeName "vc_redist.x64.exe"
; Version is read from the built dll (which gets it from VERSION in version.pri) - single source of truth
#define MyAppVersion GetVersionNumbersString(AddBackslash(SourcePath) + "dist\" + LibDirName + "\" + MyAppDllName)
#define ShellMenuDllName "GoodGitShellMenu.dll"
; Installed under a name carrying its own version (shellmenu.pro): Explorer keeps a loaded copy in use, so a new version
; installs beside it instead of replacing it
#define ShellMenuVersion GetVersionNumbersString(AddBackslash(SourcePath) + "dist\" + ShellMenuDllName)
#define ShellMenuInstalledName "GoodGitShellMenu-" + ShellMenuVersion + ".dll"
; The COM classes of shellmenu.cpp
#define CommitCommandClsid "{{B7793813-AAB8-4585-9CEA-4532D59498B2}"
#define HistoryCommandClsid "{{06EFDA21-2B22-4192-BD37-F3334BDC7451}"

[Setup]
; Fixed install identity: must never change, or upgrades stop finding existing installs
AppId={{5CAAFEAD-8D18-40E0-8D15-D674168996C4}
AppName={#MyAppName}
AppPublisher={#MyAppPublisher}
AppVersion={#MyAppVersion}
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
DisableProgramGroupPage=yes
OutputDir=.
OutputBaseFilename={#MyAppName}

ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; 10.0.17763 is 1809, the oldest Windows that Qt 6.8 supports
MinVersion=10.0.17763
WizardStyle=modern
UninstallDisplayIcon={app}\{#MyAppExeName}
SetupIconFile=app\res\goodgit.ico

; The install dir is added to the system PATH (gg is meant to be launched from a terminal in a repo);
; this makes the installer broadcast the environment change so new shells pick it up without a reboot
ChangesEnvironment=yes

; Explorer and every process showing a file dialog keep the shell menu DLL in use. Setup never replaces a copy in place
; and may leave an old one undeleted, so no process using one is offered for closing.
CloseApplicationsFilterExcludes=GoodGitShellMenu-*.dll

SolidCompression=true
LZMANumBlockThreads=4
Compression=lzma2/ultra64
LZMAUseSeparateProcess=yes
LZMABlockSize=8192

[Files]
; Both binaries have their own entry so ignoreversion forces overwrite on same-version rebuilds. Being non-wildcard
; Sources, they also make a missing one (e.g. a failed build) a hard compile error instead of a silent broken installer.
; Excludes matches by file name at any depth, so it keeps the wildcard off both.
Source: "{#SourcePath}\dist\{#MyAppExeName}"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourcePath}\dist\{#LibDirName}\{#MyAppDllName}"; DestDir: "{app}\{#LibDirName}"; Flags: ignoreversion
; No ignoreversion: an installed copy of the same version stays, and may be in use
Source: "{#SourcePath}\dist\{#ShellMenuDllName}"; DestDir: "{app}"; DestName: "{#ShellMenuInstalledName}"; Tasks: shellmenu; Flags: uninsrestartdelete
Source: "{#SourcePath}\dist\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs; Excludes: "{#VCRedistExeName},{#MyAppExeName},{#MyAppDllName},{#ShellMenuDllName}"
Source: "{#SourcePath}\dist\{#LibDirName}\{#VCRedistExeName}";  DestDir: "{tmp}"; Flags: deleteafterinstall
Source: "{#SourcePath}\LICENSE"; DestDir: "{app}"
; The texts of the licenses the syntax-highlighting library and its definitions name
Source: "{#SourcePath}\code-editor\3rdparty\kde\syntax-highlighting\LICENSES\*"; DestDir: "{app}\licenses\KSyntaxHighlighting"

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{autoprograms}\Uninstall {#MyAppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Tasks]
Name: desktopicon; Description: {cm:CreateDesktopIcon}; GroupDescription: {cm:AdditionalIcons};
; Explorer on ARM64 is an ARM64 process: it cannot load the x64 DLL
Name: shellmenu; Description: "Add Commit and History to the Explorer context menu"; Check: not IsArm64

[InstallDelete]
; Every installed version, the current one included: a copy in use stays until a later install, and the current one is
; installed again
Type: files; Name: "{app}\GoodGitShellMenu-*.dll"

[Registry]
Root: HKLM; Subkey: "SYSTEM\CurrentControlSet\Control\Session Manager\Environment"; \
	ValueType: expandsz; ValueName: "Path"; ValueData: "{olddata};{app}"; \
	Check: NeedsAddToPath(ExpandConstant('{app}'))

; The shell menu: one COM class per command, and both verbs on files and folders, on a folder's background and on drives.
; MultiSelectModel Player: the verbs take any number of selected items, not at most 15.
; CommandFlags: a separator before Commit (ECF_SEPARATORBEFORE) and after History (ECF_SEPARATORAFTER). The two sort together by key name.
Root: HKLM; Subkey: "Software\Classes\CLSID\{#CommitCommandClsid}"; Flags: uninsdeletekey; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\CLSID\{#CommitCommandClsid}\InprocServer32"; ValueType: string; ValueData: "{app}\{#ShellMenuInstalledName}"; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\CLSID\{#CommitCommandClsid}\InprocServer32"; ValueType: string; ValueName: "ThreadingModel"; ValueData: "Apartment"; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\CLSID\{#HistoryCommandClsid}"; Flags: uninsdeletekey; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\CLSID\{#HistoryCommandClsid}\InprocServer32"; ValueType: string; ValueData: "{app}\{#ShellMenuInstalledName}"; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\CLSID\{#HistoryCommandClsid}\InprocServer32"; ValueType: string; ValueName: "ThreadingModel"; ValueData: "Apartment"; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\AllFilesystemObjects\shell\GoodGit.Commit"; ValueType: string; ValueName: "ExplorerCommandHandler"; ValueData: "{#CommitCommandClsid}"; Flags: uninsdeletekey; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\AllFilesystemObjects\shell\GoodGit.Commit"; ValueType: string; ValueName: "MultiSelectModel"; ValueData: "Player"; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\AllFilesystemObjects\shell\GoodGit.Commit"; ValueType: dword; ValueName: "CommandFlags"; ValueData: "$20"; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\AllFilesystemObjects\shell\GoodGit.History"; ValueType: string; ValueName: "ExplorerCommandHandler"; ValueData: "{#HistoryCommandClsid}"; Flags: uninsdeletekey; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\AllFilesystemObjects\shell\GoodGit.History"; ValueType: string; ValueName: "MultiSelectModel"; ValueData: "Player"; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\AllFilesystemObjects\shell\GoodGit.History"; ValueType: dword; ValueName: "CommandFlags"; ValueData: "$40"; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\Directory\Background\shell\GoodGit.Commit"; ValueType: string; ValueName: "ExplorerCommandHandler"; ValueData: "{#CommitCommandClsid}"; Flags: uninsdeletekey; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\Directory\Background\shell\GoodGit.Commit"; ValueType: dword; ValueName: "CommandFlags"; ValueData: "$20"; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\Directory\Background\shell\GoodGit.History"; ValueType: string; ValueName: "ExplorerCommandHandler"; ValueData: "{#HistoryCommandClsid}"; Flags: uninsdeletekey; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\Directory\Background\shell\GoodGit.History"; ValueType: dword; ValueName: "CommandFlags"; ValueData: "$40"; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\Drive\shell\GoodGit.Commit"; ValueType: string; ValueName: "ExplorerCommandHandler"; ValueData: "{#CommitCommandClsid}"; Flags: uninsdeletekey; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\Drive\shell\GoodGit.Commit"; ValueType: dword; ValueName: "CommandFlags"; ValueData: "$20"; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\Drive\shell\GoodGit.History"; ValueType: string; ValueName: "ExplorerCommandHandler"; ValueData: "{#HistoryCommandClsid}"; Flags: uninsdeletekey; Tasks: shellmenu
Root: HKLM; Subkey: "Software\Classes\Drive\shell\GoodGit.History"; ValueType: dword; ValueName: "CommandFlags"; ValueData: "$40"; Tasks: shellmenu
; Unticking the task on an upgrade takes the menu away
Root: HKLM; Subkey: "Software\Classes\CLSID\{#CommitCommandClsid}"; Flags: deletekey; Tasks: not shellmenu
Root: HKLM; Subkey: "Software\Classes\CLSID\{#HistoryCommandClsid}"; Flags: deletekey; Tasks: not shellmenu
Root: HKLM; Subkey: "Software\Classes\AllFilesystemObjects\shell\GoodGit.Commit"; Flags: deletekey; Tasks: not shellmenu
Root: HKLM; Subkey: "Software\Classes\AllFilesystemObjects\shell\GoodGit.History"; Flags: deletekey; Tasks: not shellmenu
Root: HKLM; Subkey: "Software\Classes\Directory\Background\shell\GoodGit.Commit"; Flags: deletekey; Tasks: not shellmenu
Root: HKLM; Subkey: "Software\Classes\Directory\Background\shell\GoodGit.History"; Flags: deletekey; Tasks: not shellmenu
Root: HKLM; Subkey: "Software\Classes\Drive\shell\GoodGit.Commit"; Flags: deletekey; Tasks: not shellmenu
Root: HKLM; Subkey: "Software\Classes\Drive\shell\GoodGit.History"; Flags: deletekey; Tasks: not shellmenu

[Run]
Filename: "{tmp}\{#VCRedistExeName}"; Parameters: "/install /quiet /norestart"; StatusMsg: Installing Microsoft C++ Runtime...; Flags: runhidden waituntilterminated skipifdoesntexist

[UninstallDelete]
Type: dirifempty; Name: "{app}\{#LibDirName}"
Type: dirifempty; Name: "{app}"

[Code]
const
	EnvironmentKey = 'SYSTEM\CurrentControlSet\Control\Session Manager\Environment';

function NeedsAddToPath(Dir: string): Boolean;
var
	Path: string;
begin
	if not RegQueryStringValue(HKEY_LOCAL_MACHINE, EnvironmentKey, 'Path', Path) then
	begin
		Result := True;
		exit;
	end;
	// Semicolon-delimited exact segment match, so e.g. an existing "...\GoodGit2" does not count as present
	Result := Pos(';' + Uppercase(Dir) + ';', ';' + Uppercase(Path) + ';') = 0;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
	Path, Dir: string;
	Position: Integer;
begin
	if CurUninstallStep <> usPostUninstall then
		exit;
	if not RegQueryStringValue(HKEY_LOCAL_MACHINE, EnvironmentKey, 'Path', Path) then
		exit;

	Dir := ExpandConstant('{app}');
	Position := Pos(';' + Uppercase(Dir) + ';', ';' + Uppercase(Path) + ';');
	if Position = 0 then
		exit;

	// Position is within the ';'-wrapped copy, one ahead of the raw value; deleting Length(Dir)+1
	// characters removes the segment together with one of its two delimiters. When the segment is
	// the first entry the raw value has no leading ';', so the deletion starts at 1 and eats the
	// trailing delimiter instead.
	if Position > 1 then
		Delete(Path, Position - 1, Length(Dir) + 1)
	else
		Delete(Path, 1, Length(Dir) + 1);
	RegWriteExpandStringValue(HKEY_LOCAL_MACHINE, EnvironmentKey, 'Path', Path);
end;
