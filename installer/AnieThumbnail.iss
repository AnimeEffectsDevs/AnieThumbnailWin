; Inno Setup script for the AnimeEffects .anie thumbnail provider.
; Build:  ISCC.exe installer\AnieThumbnail.iss
; The DLL is registered with regsvr32 on install and unregistered on uninstall.

#define AppName "AnimeEffects .anie Thumbnailer"
#define AppVersion "1.0.0"
#define AppPublisher "AnimeEffectsWinThumbnailer"
#define ProviderDll "AnieThumbnail.dll"

[Setup]
AppId={{EB3D50C7-0CF8-4476-828E-2B2152B36F3A}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
DefaultDirName={autopf}\AnieThumbnail
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
OutputDir=Output
OutputBaseFilename=AnieThumbnail-{#AppVersion}-setup
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
UninstallDisplayName={#AppName}
UninstallDisplayIcon={app}\anie_thumb_cli.exe
ChangesAssociations=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Files]
Source: "..\build\Release\{#ProviderDll}"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\build\Release\anie_thumb_cli.exe"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion isreadme skipifsourcedoesntexist

[Icons]
Name: "{group}\Uninstall {#AppName}"; Filename: "{uninstallexe}"

[Code]
const
  SHCNE_ASSOCCHANGED = $08000000;
  SHCNF_IDLIST = $0000;

procedure SHChangeNotify(wEventId: LongWord; uFlags: LongWord; dwItem1, dwItem2: LongWord);
  external 'SHChangeNotify@shell32.dll stdcall';

function RunRegSvr32(const ADll: String; AUnregister: Boolean): Boolean;
var
  Params: String;
  ResultCode: Integer;
begin
  Params := '/s ';
  if AUnregister then
    Params := Params + '/u ';
  Params := Params + '"' + ADll + '"';
  Result := Exec(ExpandConstant('{win}\System32\regsvr32.exe'), Params, '',
                 SW_HIDE, ewWaitUntilTerminated, ResultCode) and (ResultCode = 0);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
  begin
    if not RunRegSvr32(ExpandConstant('{app}\{#ProviderDll}'), False) then
    begin
      MsgBox('Registering the thumbnail provider failed.' + #13#10 +
             'The shell may not show .anie thumbnails until the DLL is registered.',
             mbError, MB_OK);
    end;
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, 0, 0);
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
  begin
    RunRegSvr32(ExpandConstant('{app}\{#ProviderDll}'), True);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, 0, 0);
  end;
end;
