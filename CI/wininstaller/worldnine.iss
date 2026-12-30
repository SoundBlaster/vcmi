#ifdef Heroes3D
  #define ProductName "VCMI WorldNine 3D"
  #define Suffix "-3D"
#else
  #define ProductName "VCMI WorldNine"
  #define Suffix ""
#endif

[Setup]
AppId=VCMI.WorldNine{#Suffix}.x64
AppName={#ProductName}
AppVersion=Alpha {#Build}
DefaultDirName={localappdata}\Programs\{#ProductName}
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
OutputBaseFilename=VCMI-WorldNine{#Suffix}-x64-Setup
SetupIconFile=..\..\clientapp\icons\vcmi.ico
UninstallDisplayIcon={app}\VCMI_launcher.exe
LicenseFile=..\..\license.txt
SolidCompression=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "russian"; MessagesFile: "compiler:Languages\Russian.isl"

[Files]
Source: "{#Payload}\*"; DestDir: "{app}"; Excludes: "*.pdb,*.lib,*.exp,*.ilk"; Flags: recursesubdirs createallsubdirs ignoreversion
Source: "worldnine-dirs.json"; DestDir: "{app}\config"; DestName: "dirs.json"; Flags: onlyifdoesntexist
Source: "..\..\license.txt"; DestDir: "{app}"
#ifdef Heroes3D
Source: "..\..\client\lib\hd2d\LICENSE"; DestDir: "{app}\LICENSES\hd2d"
Source: "..\..\client\lib\hd2d\Khronos.txt"; DestDir: "{app}\LICENSES\hd2d"
#endif

[Icons]
Name: "{userprograms}\{#ProductName}"; Filename: "{app}\VCMI_launcher.exe"; WorkingDir: "{app}"

[Run]
Filename: "{app}\VCMI_launcher.exe"; WorkingDir: "{app}"; Flags: nowait postinstall skipifsilent
