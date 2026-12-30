; SPDX-License-Identifier: GPL-3.0-or-later
;
; The installer, made by scripts\package.ps1:
;   ISCC /DVersion=1.2.3 /DApp=FOLDER /DIcon=FILE /DOutput=FOLDER scripts\installer.iss
; It installs for the current user, without administrator rights. The systems are in the user's own
; folder (iBolo64\instances) and stay, whatever is installed or removed.

[Setup]
AppId={{6E0B5A52-7C39-4E0F-9D5B-3B1F64A1B064}
AppName=iBolo64
AppVersion={#Version}
AppVerName=iBolo64 {#Version}
VersionInfoVersion={#Version}
DefaultDirName={autopf}\iBolo64
DefaultGroupName=iBolo64
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
MinVersion=10.0
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
SetupIconFile={#Icon}
UninstallDisplayIcon={app}\iBolo64.exe
LicenseFile={#App}\licenses\LICENSE
OutputDir={#Output}
OutputBaseFilename=iBolo64-setup
; A running iOS is not to be cut off: see InUse below.
CloseApplications=no

[Languages]
; The first one is for the languages that are not here.
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "zh"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"
Name: "zht"; MessagesFile: "compiler:Languages\ChineseTraditional.isl"
Name: "ja"; MessagesFile: "compiler:Languages\Japanese.isl"
Name: "ko"; MessagesFile: "compiler:Languages\Korean.isl"

[CustomMessages]
en.InUse=iBolo64 is running. Shut down iOS and close the iBolo64 window first, then try again.
zh.InUse=iBolo64 正在运行。请先关闭 iOS 和 iBolo64 窗口，然后重试。
zht.InUse=iBolo64 正在執行。請先將 iOS 關機並關閉 iBolo64 視窗，然後重試。
ja.InUse=iBolo64 が実行中です。iOS を終了し、iBolo64 のウィンドウを閉じてからやり直してください。
ko.InUse=iBolo64가 실행 중입니다. iOS를 종료하고 iBolo64 창을 닫은 후 다시 시도하십시오.
en.Kept=iBolo64 has been removed. The iOS systems and their data are still in:%n%n%1%n%nYou can delete that folder if you no longer need it.
zh.Kept=iBolo64 已卸载。iOS 系统和其中的数据仍保留在：%n%n%1%n%n如不再需要，可自行删除该文件夹。
zht.Kept=iBolo64 已解除安裝。iOS 系統和其中的資料仍保留在：%n%n%1%n%n如不再需要，可自行刪除該資料夾。
ja.Kept=iBolo64 をアンインストールしました。iOS システムとそのデータは次の場所に残っています：%n%n%1%n%n不要な場合は、このフォルダーを削除してください。
ko.Kept=iBolo64를 제거했습니다. iOS 시스템과 데이터는 다음 위치에 남아 있습니다.%n%n%1%n%n더 이상 필요하지 않으면 이 폴더를 삭제하십시오.

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[InstallDelete]
; What an earlier version had and this one has not.
Type: filesandordirs; Name: "{app}\bin"
Type: filesandordirs; Name: "{app}\licenses"

[Files]
Source: "{#App}\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion

[Icons]
Name: "{group}\iBolo64"; Filename: "{app}\iBolo64.exe"
Name: "{autodesktop}\iBolo64"; Filename: "{app}\iBolo64.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\iBolo64.exe"; Description: "{cm:LaunchProgram,iBolo64}"; Flags: nowait postinstall skipifsilent

[Code]
// A program that runs cannot be opened for writing.
function Busy(const Name: String): Boolean;
var
  Stream: TFileStream;
begin
  Result := False;
  if not FileExists(Name) then
    Exit;
  try
    Stream := TFileStream.Create(Name, fmOpenReadWrite or fmShareDenyNone);
    Stream.Free;
  except
    Result := True;
  end;
end;

function InUse: Boolean;
begin
  Result := Busy(ExpandConstant('{app}\bin\ikernel.exe')) or Busy(ExpandConstant('{app}\iBolo64.exe')) or
    Busy(ExpandConstant('{app}\bin\density.exe'));
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  if InUse then
    Result := CustomMessage('InUse')
  else
    Result := '';
end;

function InitializeUninstall: Boolean;
begin
  Result := True;
  while Result and InUse do
    Result := SuppressibleMsgBox(CustomMessage('InUse'), mbError, MB_RETRYCANCEL, IDCANCEL) = IDRETRY;
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
var
  Home: String;
begin
  Home := GetEnv('USERPROFILE') + '\iBolo64';
  if (Step = usPostUninstall) and DirExists(Home) then
    SuppressibleMsgBox(FmtMessage(CustomMessage('Kept'), [Home]), mbInformation, MB_OK, IDOK);
end;
