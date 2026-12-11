; ArtemisSDR-NXT Inno Setup Installer Script
; ArtemisSDR-NXT is a modified version of AetherSDR (GPL v3) by K0KOZ.
; Version is passed via /DAPP_VERSION=x.y.z from the build script.

#ifndef APP_VERSION
  #define APP_VERSION "0.0.0"
#endif

#ifndef DEPLOY_DIR
  #define DEPLOY_DIR "..\..\deploy"
#endif
#ifndef APP_SOURCE_EXE
  #define APP_SOURCE_EXE "AetherSDR.exe"
#endif
#define APP_NAME "ArtemisSDR-NXT"
#define APP_EXE "ArtemisSDR-NXT.exe"

[Setup]
; Own AppId: installs side by side with AetherSDR and never upgrades or
; uninstalls it.
AppId={{41022B6F-2618-4D9B-A8E3-8FC16BA369E2}
AppName={#APP_NAME}
AppVersion={#APP_VERSION}
AppVerName={#APP_NAME} {#APP_VERSION}
AppPublisher=K0KOZ
AppPublisherURL=https://github.com/kk68/ArtemisSDR-NXT
AppSupportURL=https://github.com/kk68/ArtemisSDR-NXT/issues
AppUpdatesURL=https://github.com/kk68/ArtemisSDR-NXT/releases
AppCopyright=Copyright (C) AetherSDR contributors; ArtemisSDR-NXT modifications (C) K0KOZ
AppComments=Based on AetherSDR (https://github.com/aethersdr/AetherSDR), GPL v3. Modified by K0KOZ; not an official AetherSDR build.
LicenseFile=..\..\LICENSE
DefaultDirName={autopf}\{#APP_NAME}
DefaultGroupName={#APP_NAME}
UninstallDisplayIcon={app}\{#APP_EXE}
SetupIconFile=ArtemisSDR-NXT.ico
OutputBaseFilename={#APP_NAME}-v{#APP_VERSION}-Windows-x64-setup
OutputDir=..\..
Compression=lzma2/ultra64
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
WizardStyle=modern
DisableWelcomePage=no
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Messages]
FinishedLabel=It's time to get on the air.%n%nSetup has finished installing [name] on your computer. The application may be launched by selecting the installed shortcuts.
FinishedLabelNoIcons=It's time to get on the air.%n%nSetup has finished installing [name] on your computer.

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
; The build produces AetherSDR.exe (internal target name); it is installed
; under the product name.
Source: "{#DEPLOY_DIR}\{#APP_SOURCE_EXE}"; DestDir: "{app}"; DestName: "{#APP_EXE}"; Flags: ignoreversion
#ifdef VC_RUNTIME_DIR
Source: "{#DEPLOY_DIR}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs; Excludes: "{#APP_SOURCE_EXE},*.pdb,concrt140.dll,msvcp140*.dll,vccorlib140.dll,vcruntime140*.dll,vcomp140*.dll,dvcodec*.dll,libdvcodec*,codecs\*"
Source: "{#VC_RUNTIME_DIR}\*.dll"; DestDir: "{app}"; Flags: ignoreversion
#else
Source: "{#DEPLOY_DIR}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs; Excludes: "{#APP_SOURCE_EXE},*.pdb,dvcodec*.dll,libdvcodec*,codecs\*"
#endif
; Licence texts and third-party notices required by the GPL/LGPL and by the
; bundled components; licenses\SOURCE-OFFER.md says where the source is.
Source: "..\..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\THIRD_PARTY_LICENSES"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\licenses\*"; DestDir: "{app}\licenses"; Flags: ignoreversion recursesubdirs createallsubdirs

#ifdef NO_CUDA
[InstallDelete]
; CPU-only variant installed over a CUDA build: the exe no longer imports
; cuBLAS, so the 477 MB left behind by the previous install is dead weight.
Type: files; Name: "{app}\cublas64_*.dll"
Type: files; Name: "{app}\cublasLt64_*.dll"
#endif

[Icons]
Name: "{group}\{#APP_NAME}"; Filename: "{app}\{#APP_EXE}"
Name: "{group}\Uninstall {#APP_NAME}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#APP_NAME}"; Filename: "{app}\{#APP_EXE}"; Tasks: desktopicon

[Run]
; Keep the established per-user install scope. Elevate only this program-scoped
; firewall update, replacing any prior rule in one UAC operation.
Filename: "{cmd}"; Parameters: "/D /C ""netsh advfirewall firewall delete rule name=""ArtemisSDR-NXT D-STAR Waveform RX"" >NUL 2>&1 & netsh advfirewall firewall add rule name=""ArtemisSDR-NXT D-STAR Waveform RX"" dir=in action=allow program=""{app}\aether-dv-waveform.exe"" enable=yes profile=any protocol=UDP"""; WorkingDir: "{sys}"; Verb: "runas"; StatusMsg: "Configuring Windows Firewall for D-STAR reception..."; Flags: shellexec runhidden waituntilterminated; Check: FileExists(ExpandConstant('{app}\aether-dv-waveform.exe'))
Filename: "{app}\{#APP_EXE}"; Description: "Launch {#APP_NAME}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""ArtemisSDR-NXT D-STAR Waveform RX"""; Verb: "runas"; Flags: shellexec runhidden waituntilterminated; RunOnceId: "RemoveDStarWaveformFirewallRule"
