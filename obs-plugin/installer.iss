#define MyAppName "Phone OBS Cam Plugin"
#define MyAppVersion "2.0.0"
#define MyAppPublisher "mehraani.ir"
#define MyAppURL "https://www.mehraani.ir"

[Setup]
AppId={{9A6B5C1E-4D2E-4F1A-9E88-7C3D2E1B9F01}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}
AppUpdatesURL={#MyAppURL}
DefaultDirName={code:GetObsDir}
DisableProgramGroupPage=yes
OutputDir=..\dist
OutputBaseFilename=PhoneOBSCam-Setup
Compression=lzma2
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
DirExistsWarning=no
WizardStyle=modern

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Files]
Source: "build\Release\phone-obs-cam.dll"; DestDir: "{app}\obs-plugins\64bit"; Flags: ignoreversion
Source: "..\dist\PhoneOBSCam.apk"; DestDir: "{app}\obs-plugins\64bit\phone-obs-cam-mobile"; Flags: ignoreversion

[Icons]
Name: "{commonprograms}\Phone OBS Cam\Open Control Panel"; Filename: "http://127.0.0.1:8765"
Name: "{commonprograms}\Phone OBS Cam\Mobile App Folder (APK)"; Filename: "{app}\obs-plugins\64bit\phone-obs-cam-mobile"

[Run]
Filename: "netsh"; Parameters: "advfirewall firewall add rule name=""Phone OBS Cam TCP 8766"" dir=in action=allow protocol=TCP localport=8766"; Flags: runhidden
Filename: "netsh"; Parameters: "advfirewall firewall add rule name=""Phone OBS Cam HTTP 8765"" dir=in action=allow protocol=TCP localport=8765"; Flags: runhidden
Filename: "netsh"; Parameters: "advfirewall firewall add rule name=""Phone OBS Cam UDP 8767"" dir=in action=allow protocol=UDP localport=8767"; Flags: runhidden

[UninstallRun]
Filename: "netsh"; Parameters: "advfirewall firewall delete rule name=""Phone OBS Cam TCP 8766"""; Flags: runhidden; RunOnceId: "DelRule8766"
Filename: "netsh"; Parameters: "advfirewall firewall delete rule name=""Phone OBS Cam HTTP 8765"""; Flags: runhidden; RunOnceId: "DelRule8765"
Filename: "netsh"; Parameters: "advfirewall firewall delete rule name=""Phone OBS Cam UDP 8767"""; Flags: runhidden; RunOnceId: "DelRule8767"

[Code]
function GetObsDir(Param: String): String;
var
  ObsPath: String;
begin
  if RegQueryStringValue(HKLM, 'SOFTWARE\OBS Studio', '', ObsPath) and DirExists(ObsPath) then
    Result := ObsPath
  else if DirExists(ExpandConstant('{commonpf64}\obs-studio')) then
    Result := ExpandConstant('{commonpf64}\obs-studio')
  else
    Result := ExpandConstant('{commonpf64}\obs-studio');
end;
