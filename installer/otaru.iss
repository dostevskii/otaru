; OTARU's installer (Inno Setup 7.1.1). tools/make-installer.ps1 runs it: it fills the stage folder and passes /DStage, /DOutput and /DVersion.
; Program Files, so no other program of the user's can put a DLL beside OTARU. The user's own data (%LOCALAPPDATA%\OTARU, Documents\OTARU,
; Pictures\OTARU) is not named here at all: neither an update nor the uninstaller touches it.
#ifndef Stage
  #error run tools/make-installer.ps1
#endif

[Setup]
AppId={{D98FFE8A-D11B-4027-8AE1-7546E5A39918}
AppName=OTARU
AppVersion={#Version}
AppVerName=OTARU {#Version}
AppPublisher=FRAMEWORKS
AppPublisherURL=https://frwks.studio
AppSupportURL=https://github.com/frwks-studio/otaru
AppContact=producer@frwks.studio
AppCopyright=(C) 2026 FRAMEWORKS. GPL-3.0-only
VersionInfoVersion={#Version}
DefaultDirName={autopf}\OTARU
DefaultGroupName=OTARU
DisableProgramGroupPage=yes
UninstallDisplayIcon={app}\otaru.exe
SetupIconFile=..\app\otaru.ico
WizardStyle=modern
LicenseFile={#Stage}\LICENSE
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
PrivilegesRequired=admin
; /CURRENTUSER on the command line only: an install without the administrator's password (and the installer's own test)
PrivilegesRequiredOverridesAllowed=commandline
Compression=lzma2/max
SolidCompression=yes
OutputDir={#Output}
OutputBaseFilename=OTARU-{#Version}-setup

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "ko"; MessagesFile: "compiler:Languages\Korean.isl"

[CustomMessages]
en.Converter=OTARU Catalog Converter
ko.Converter=OTARU 카탈로그 변환
en.NoVulkan=This PC has no Vulkan driver, which OTARU needs to use the graphics card. Update the graphics card's driver, then start OTARU.
ko.NoVulkan=이 PC에는 OTARU가 그래픽카드를 쓰는 데 필요한 Vulkan 드라이버가 없습니다. 그래픽카드 드라이버를 업데이트한 다음 OTARU를 실행하세요.

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[InstallDelete]
; the program's own data of an earlier version: films, shaders and fonts that are gone must not stay
Type: filesandordirs; Name: "{app}\data"; Check: IsUpdate
Type: filesandordirs; Name: "{app}\shaders"; Check: IsUpdate
Type: filesandordirs; Name: "{app}\fonts"; Check: IsUpdate

[Files]
Source: "{#Stage}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs

[Icons]
Name: "{group}\OTARU"; Filename: "{app}\otaru.exe"
Name: "{group}\{cm:Converter}"; Filename: "{app}\otaru-convert.exe"
Name: "{autodesktop}\OTARU"; Filename: "{app}\otaru.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\otaru.exe"; Description: "{cm:LaunchProgram,OTARU}"; Flags: nowait postinstall skipifsilent runasoriginaluser

[Code]
function IsUpdate: Boolean;   // only a folder that holds OTARU: another folder's data and shaders are not ours to delete
begin
  Result := FileExists(ExpandConstant('{app}\otaru.exe'));
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and not FileExists(ExpandConstant('{sys}\vulkan-1.dll')) then
    SuppressibleMsgBox(CustomMessage('NoVulkan'), mbInformation, MB_OK, IDOK);
end;
