#ifndef AppVersion
  #error AppVersion must be supplied by build_release.ps1 from the configured VERSION
#endif
#ifndef PackageDir
  #error PackageDir must point to the deployed application
#endif
#ifndef NumericVersion
  #error NumericVersion must contain the numeric Windows version
#endif
#ifndef OutputDir
  #error OutputDir must point to the release directory
#endif

#ifndef Compiler
  #error Compiler must identify the configured toolchain
#endif

[Setup]
AppId={{2B7F5CF1-ABF4-4992-899D-B0A17F8DA51E}
AppName=Fora.Deck
AppVersion={#AppVersion}
AppVerName=Fora.Deck {#AppVersion}
AppPublisher=ForaSource
AppPublisherURL=https://github.com/ForaSource/Fora.Deck
DefaultDirName={localappdata}\Programs\Fora.Deck
DefaultGroupName=Fora.Deck
UsePreviousGroup=no
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
LicenseFile={#PackageDir}\LICENSE
SetupIconFile=..\assets\foradeck.ico
OutputDir={#OutputDir}
OutputBaseFilename=Fora.Deck-{#AppVersion}-windows-x64-{#Compiler}-setup
VersionInfoVersion={#NumericVersion}
VersionInfoProductVersion={#NumericVersion}
VersionInfoTextVersion={#AppVersion}
VersionInfoProductTextVersion={#AppVersion}
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
UninstallDisplayIcon={app}\foradeck.exe
CloseApplications=yes
RestartApplications=no
SetupLogging=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "russian"; MessagesFile: "compiler:Languages\Russian.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[InstallDelete]
Type: files; Name: "{app}\portable.flag"
Type: files; Name: "{app}\XLibrary.exe"
Type: files; Name: "{app}\build-info.json"
Type: files; Name: "{app}\Fora.Service.msi"
Type: files; Name: "{userprograms}\XLibrary\XLibrary.lnk"
Type: files; Name: "{userprograms}\XLibrary\Fora.Deck.lnk"
Type: dirifempty; Name: "{userprograms}\XLibrary"
Type: files; Name: "{autodesktop}\XLibrary.lnk"

[Files]
Source: "{#PackageDir}\*"; DestDir: "{app}"; Excludes: "portable.flag,data\*"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\assets\foradeck.ico"; DestDir: "{app}"; DestName: "foradeck-shortcut.ico"; Flags: ignoreversion

[Icons]
Name: "{group}\Fora.Deck"; Filename: "{app}\foradeck.exe"; IconFilename: "{app}\foradeck-shortcut.ico"
Name: "{autodesktop}\Fora.Deck"; Filename: "{app}\foradeck.exe"; IconFilename: "{app}\foradeck-shortcut.ico"; Check: ShouldCreateDesktopShortcut

[Run]
Filename: "{app}\foradeck.exe"; Description: "{cm:LaunchProgram,Fora.Deck}"; Flags: nowait postinstall skipifsilent

[Code]
var
  HadDesktopShortcut: Boolean;

procedure InitializeWizard;
begin
  HadDesktopShortcut := FileExists(ExpandConstant('{autodesktop}\Fora.Deck.lnk')) or
    FileExists(ExpandConstant('{autodesktop}\XLibrary.lnk'));
end;

function ShouldCreateDesktopShortcut: Boolean;
begin
  Result := HadDesktopShortcut or WizardIsTaskSelected('desktopicon');
end;
