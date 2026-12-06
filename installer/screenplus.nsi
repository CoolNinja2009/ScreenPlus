; Screen+ Setup: per-user installer (NSIS 3, Modern UI 2). No administrator rights needed.
;
; Built by CMake when makensis is available, or by hand:
;   makensis /DVERSION=1.2.3 /DSTAGE=<folder with ScreenPlus.exe> /DOUTFILE=<setup.exe> installer\screenplus.nsi
; STAGE is the build output: ScreenPlus.exe, ScreenPlus.com (terminal), the FFmpeg DLLs, licenses\ and samples\.
;
; Silent install: Setup.exe /S [/DEFAULT | /CLEAN] [/NOURL] [/NOSAMPLES] [/VCRUN] [/UPDATE] [/D=<install folder>]   (/D must be last)
; /UPDATE is how Screen+'s auto update runs it: Screen+ is started again (in the notification area) afterwards.
; An existing installation is found automatically and updated in place, keeping the library.
; Installation types (applied by Screen+ on its next launch via HKCU\Software\ScreenPlus\SetupMode):
;   default - Singularity, Koi Pond and Aurora samples (+ the other samples: optional feature below) + automatic import of Lively Wallpaper's library
;   clean   - empty library, no sample, no automatic Lively import
;   keep    - update of an existing installation: nothing is changed (SetupMode is not written)
; Optional feature "Video import from web links" (on unless /NOURL or turned off before): setup runs
; `ScreenPlus.com tools install`, which downloads the pinned yt-dlp + QuickJS-NG releases (~20 MB, SHA-256
; verified) into %LOCALAPPDATA%\ScreenPlus\tools, so this installer stays small. Off: the app hides its
; link button (HKCU\Software\ScreenPlus\UrlImport = 0) and downloaded tools are removed.
; Optional feature "Sample wallpapers" (default installation; on unless /NOSAMPLES): setup bundles only Singularity, Koi Pond and Aurora and
; runs `ScreenPlus.com samples install`, which downloads this release's ScreenPlus-<version>-samples.zip from GitHub
; (~35 MB, size and SHA-256 pinned at build time) into $INSTDIR\samples, so this installer stays small; the app adds
; them to the library on its next start. An update ("keep") offers it (ticked) only when the samples it downloaded
; earlier changed (samples\samples.id vs SAMPLES_ID); the new files then replace theirs, and the library is left as it is.
; Prerequisite of "Make wallpaper cooler" (ONNX Runtime): the Microsoft Visual C++ 2015-2022 runtime (x64) 14.44 or
; newer. When it is missing or older, the Optional Features page offers it (ticked); setup then runs
; `ScreenPlus.com vcredist install`, which downloads Microsoft's installer (SHA-256 verified) and runs it; Windows
; asks for administrator permission. A silent install skips it (no prompt in unattended installs) unless /VCRUN.

Unicode true
ManifestDPIAware true
SetCompressor /SOLID lzma

!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "nsDialogs.nsh"
!include "FileFunc.nsh"
!include "x64.nsh"
!include "WinVer.nsh"
!include "WordFunc.nsh"

!ifndef VERSION
  !define VERSION "1.0.0"
!endif
!ifndef NUMERIC_VERSION
  !define NUMERIC_VERSION "${VERSION}"
!endif
!ifndef STAGE
  !define STAGE "..\build"
!endif
!ifndef OUTFILE
  !define OUTFILE "..\build\ScreenPlus-Setup-${VERSION}.exe"
!endif
; Space for what setup downloads (NSIS counts only embedded files): the build writes sizes.nsh beside its output.
!include /NONFATAL "${STAGE}\sizes.nsh"
!ifndef SAMPLES_KB
  !define SAMPLES_KB 45000
!endif
!ifndef SAMPLES_DL_MB
  !define SAMPLES_DL_MB 35
!endif
!ifndef SAMPLES_ID
  !define SAMPLES_ID unknown
!endif
!define /math SAMPLES_MB ${SAMPLES_KB} / 1024
!define URL_TOOLS_KB 20500   ; yt-dlp + QuickJS-NG, in the data folder

!define APP_NAME     "Screen+"
!define APP_EXE      "ScreenPlus.exe"
!define APP_KEY      "Software\ScreenPlus"
!define UNINST_KEY   "Software\Microsoft\Windows\CurrentVersion\Uninstall\ScreenPlus"
!define RUN_KEY      "Software\Microsoft\Windows\CurrentVersion\Run"
!define APPROVED_KEY "Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run"

Name "${APP_NAME}"
Caption "${APP_NAME} ${VERSION} Setup"
OutFile "${OUTFILE}"
InstallDir "$LOCALAPPDATA\Programs\ScreenPlus"
InstallDirRegKey HKCU "${UNINST_KEY}" "InstallLocation"
RequestExecutionLevel user
BrandingText "${APP_NAME} ${VERSION}"

VIProductVersion "${NUMERIC_VERSION}.0"
VIAddVersionKey "ProductName" "${APP_NAME}"
VIAddVersionKey "CompanyName" "Screen+"
VIAddVersionKey "OriginalFilename" "ScreenPlus-Setup-${VERSION}.exe"
VIAddVersionKey "FileDescription" "${APP_NAME} Setup"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "Copyright (c) 2026 Screen+ contributors"

; ------------------------------------------------------------------ look
!define MUI_ICON "..\resources\app.ico"
!define MUI_UNICON "..\resources\app.ico"
!define MUI_WELCOMEFINISHPAGE_BITMAP "wizard.bmp"
!define MUI_UNWELCOMEFINISHPAGE_BITMAP "wizard.bmp"
!define MUI_HEADERIMAGE
!define MUI_HEADERIMAGE_RIGHT
!define MUI_HEADERIMAGE_BITMAP "header.bmp"
!define MUI_HEADERIMAGE_UNBITMAP "header.bmp"
!define MUI_ABORTWARNING

; ------------------------------------------------------------------ state
Var InstMode        ; "keep" (update in place) | "default" | "clean"
Var OptStartup      ; 1 = start with Windows
Var OptDesktop      ; 1 = desktop shortcut
Var OptUrl          ; 1 = video import from web links (downloads yt-dlp + QuickJS-NG)
Var OptSamples      ; 1 = download the other sample wallpapers (default installation, or an update when they changed)
Var SamplesStale    ; 1 = the folder holds downloaded samples older than this release's
Var VcNeeded        ; 1 = the Visual C++ runtime that Make wallpaper cooler needs is missing or too old
Var OptVc           ; 1 = install it now
Var Relaunch        ; 1 = /UPDATE: Screen+'s auto update ran this setup; start Screen+ again afterwards
Var Existing        ; folder of an installed Screen+, "" when none was found
Var ExistingVer
Var WelcomeText
Var hKeep
Var hDefault
Var hClean
Var hStartup
Var hDesktop
Var hUrl
Var hSamples
Var hVc

; ------------------------------------------------------------------ pages
!define MUI_WELCOMEPAGE_TEXT "$WelcomeText"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "..\LICENSE"
Page custom InstallTypePage InstallTypeLeave
Page custom OptionsPage OptionsLeave
!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipWhenUpdating
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_RUN "$INSTDIR\${APP_EXE}"
!define MUI_FINISHPAGE_RUN_TEXT "Launch ${APP_NAME}"
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

; Waits (up to 10 s) until no Screen+ instance holds its single-instance mutex.
!macro WaitForExit
  StrCpy $1 0
  ${Do}
    System::Call 'kernel32::OpenMutexW(i 0x00100000, i 0, w "Local\ScreenPlus.Instance.v1") p.r2'
    ${If} $2 = 0
      ${Break}
    ${EndIf}
    System::Call 'kernel32::CloseHandle(p r2)'
    Sleep 250
    IntOp $1 $1 + 1
  ${LoopUntil} $1 >= 40
!macroend

; Asks a running Screen+ (and its renderer processes) to exit, then waits until its files can be replaced.
!macro StopScreenPlus
  ${If} ${FileExists} "$INSTDIR\${APP_EXE}"
    DetailPrint "Closing ${APP_NAME}..."
    nsExec::Exec '"$INSTDIR\${APP_EXE}" --exit'
    Pop $0
    !insertmacro WaitForExit
    StrCpy $1 0
    ${Do}
      ClearErrors
      FileOpen $2 "$INSTDIR\${APP_EXE}" a
      ${IfNot} ${Errors}
        FileClose $2
        ${Break}
      ${EndIf}
      Sleep 250
      IntOp $1 $1 + 1
    ${LoopUntil} $1 >= 40
  ${EndIf}
  ; the Bare window is its own process, which --exit doesn't close: ask it to close, then end it
  ${If} ${FileExists} "$INSTDIR\screenplus-bare-ui.exe"
    nsExec::Exec 'taskkill /IM screenplus-bare-ui.exe'
    Pop $0
    StrCpy $1 0
    ${Do}
      ClearErrors
      FileOpen $2 "$INSTDIR\screenplus-bare-ui.exe" a
      ${IfNot} ${Errors}
        FileClose $2
        ${Break}
      ${EndIf}
      ${If} $1 = 12
        nsExec::Exec 'taskkill /F /IM screenplus-bare-ui.exe'
        Pop $0
      ${EndIf}
      Sleep 250
      IntOp $1 $1 + 1
    ${LoopUntil} $1 >= 40
  ${EndIf}
!macroend

; Looks for an installed copy: the uninstall entry (also written by the 1.0.0 setup), the
; "Start with Windows" entry, then the default folder. Copies without an uninstaller
; (portable or development builds) are never treated as installations.
Function FindExisting
  StrCpy $Existing ""
  ReadRegStr $0 HKCU "${UNINST_KEY}" "InstallLocation"
  ${If} $0 != ""
  ${AndIf} ${FileExists} "$0\${APP_EXE}"
    StrCpy $Existing $0
  ${EndIf}
  ${If} $Existing == ""
    ReadRegStr $0 HKCU "${RUN_KEY}" "ScreenPlus"          ; "<folder>\ScreenPlus.exe" --startup (older: --tray)
    ${WordReplace} $0 '"' "" "+" $0
    ${WordReplace} $0 " --startup" "" "+" $0
    ${WordReplace} $0 " --tray" "" "+" $0
    ${GetParent} $0 $0
    ${If} $0 != ""
    ${AndIf} ${FileExists} "$0\uninstall.exe"
      StrCpy $Existing $0
    ${EndIf}
  ${EndIf}
  ${If} $Existing == ""
  ${AndIf} ${FileExists} "$LOCALAPPDATA\Programs\ScreenPlus\uninstall.exe"
    StrCpy $Existing "$LOCALAPPDATA\Programs\ScreenPlus"
  ${EndIf}
  ${If} $Existing != ""
    ReadRegStr $ExistingVer HKCU "${UNINST_KEY}" "DisplayVersion"
    ${If} $ExistingVer == ""
      ${GetFileVersion} "$Existing\${APP_EXE}" $ExistingVer
    ${EndIf}
  ${EndIf}
FunctionEnd

; $VcNeeded = 1 unless the Visual C++ 2015-2022 runtime (x64) 14.44 or newer is installed: ONNX Runtime ("Make
; wallpaper cooler") is built with that toolset. Keep in step with VCRUN_MIN_MINOR in src/common/webfetch.c.
; $SamplesStale = 1 when the folder on the stack holds downloaded samples that differ from this release's: samples.id
; is their content (SAMPLES_ID); 1.9.4 and older wrote download.sha256 instead.
Function CheckSamples
  Exch $R0
  Push $R1
  StrCpy $SamplesStale 0
  ${If} ${FileExists} "$R0\samples\download.sha256"
    StrCpy $SamplesStale 1
  ${ElseIf} ${FileExists} "$R0\samples\samples.id"
    FileOpen $R1 "$R0\samples\samples.id" r
    FileRead $R1 $R0 64
    FileClose $R1
    ${If} $R0 != "${SAMPLES_ID}"
      StrCpy $SamplesStale 1
    ${EndIf}
  ${EndIf}
  Pop $R1
  Pop $R0
FunctionEnd

Function NeedVcRuntime
  StrCpy $VcNeeded 1
  SetRegView 64
  ReadRegDWORD $0 HKLM "SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64" "Installed"
  ReadRegDWORD $1 HKLM "SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64" "Major"
  ReadRegDWORD $2 HKLM "SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64" "Minor"
  SetRegView 32
  ${If} $0 = 1
    ${If} $1 > 14
      StrCpy $VcNeeded 0
    ${ElseIf} $1 = 14
    ${AndIf} $2 >= 44
      StrCpy $VcNeeded 0
    ${EndIf}
  ${EndIf}
FunctionEnd

Function .onInit
  ${IfNot} ${RunningX64}
  ${OrIfNot} ${AtLeastWin10}
    MessageBox MB_OK|MB_ICONSTOP "${APP_NAME} requires 64-bit Windows 10 or Windows 11." /SD IDOK
    Abort
  ${EndIf}
  StrCpy $InstMode "default"
  StrCpy $OptStartup 1
  StrCpy $OptDesktop 1
  StrCpy $OptSamples 1
  StrCpy $OptUrl 1
  ReadINIStr $0 "$LOCALAPPDATA\ScreenPlus\config.ini" "settings" "url_import"
  ${If} $0 == "0"                                     ; turned off in an earlier installation
    StrCpy $OptUrl 0
  ${EndIf}
  Call NeedVcRuntime
  StrCpy $OptVc $VcNeeded
  ${If} ${Silent}
    StrCpy $OptVc 0                                   ; no administrator prompt in an unattended install (/VCRUN asks for it)
  ${EndIf}
  StrCpy $WelcomeText "Setup will install ${APP_NAME} ${VERSION} for your account.$\r$\n$\r$\nClick Next to continue."

  Call FindExisting
  ${If} $Existing != ""
    ; Update in place: same folder, keep the library and the current startup / shortcut choices.
    StrCpy $INSTDIR $Existing
    StrCpy $InstMode "keep"
    ReadRegStr $0 HKCU "${RUN_KEY}" "ScreenPlus"          ; before 1.8.5: the Run entry
    ${If} $0 == ""
      nsExec::Exec '"$Existing\ScreenPlus.com" startup'   ; 1.8.5 on: the logon task (exit code 0 = on)
      Pop $0
      ${If} $0 != 0
        StrCpy $OptStartup 0
      ${EndIf}
    ${EndIf}
    ${IfNot} ${FileExists} "$DESKTOP\${APP_NAME}.lnk"
      StrCpy $OptDesktop 0
    ${EndIf}
    ${VersionCompare} "${NUMERIC_VERSION}" "$ExistingVer" $0
    ${If} $0 == 2
      ${If} ${Cmd} `MessageBox MB_YESNO|MB_ICONEXCLAMATION "A newer version of ${APP_NAME} ($ExistingVer) is installed in:$\r$\n$Existing$\r$\n$\r$\nReplace it with the older version ${VERSION}?" /SD IDYES IDNO`
        Abort
      ${EndIf}
      StrCpy $WelcomeText "Setup will replace ${APP_NAME} $ExistingVer in$\r$\n$Existing$\r$\nwith version ${VERSION}. Your library and settings are kept.$\r$\n$\r$\nClick Next to continue."
    ${ElseIf} $0 == 0
      StrCpy $WelcomeText "${APP_NAME} ${VERSION} is already installed in$\r$\n$Existing$\r$\n$\r$\nSetup will reinstall it. Your library and settings are kept.$\r$\n$\r$\nClick Next to continue."
    ${Else}
      StrCpy $WelcomeText "Setup will update ${APP_NAME} $ExistingVer in$\r$\n$Existing$\r$\nto version ${VERSION}. Your library and settings are kept.$\r$\n$\r$\nClick Next to continue."
    ${EndIf}
  ${EndIf}

  ${GetParameters} $R0
  ClearErrors
  ${GetOptions} $R0 "/CLEAN" $R1
  ${IfNot} ${Errors}
    StrCpy $InstMode "clean"
  ${EndIf}
  ClearErrors
  ${GetOptions} $R0 "/DEFAULT" $R1
  ${IfNot} ${Errors}
    StrCpy $InstMode "default"
  ${EndIf}
  ClearErrors
  ${GetOptions} $R0 "/NOURL" $R1
  ${IfNot} ${Errors}
    StrCpy $OptUrl 0
  ${EndIf}
  ClearErrors
  ${GetOptions} $R0 "/NOSAMPLES" $R1
  ${IfNot} ${Errors}
    StrCpy $OptSamples 0
  ${EndIf}
  ClearErrors
  ${GetOptions} $R0 "/VCRUN" $R1
  ${IfNot} ${Errors}
    StrCpy $OptVc $VcNeeded
  ${EndIf}
  ClearErrors
  ${GetOptions} $R0 "/UPDATE" $R1
  ${IfNot} ${Errors}
    StrCpy $Relaunch 1
    StrCpy $OptSamples 0     ; auto update: the app's own "Sample wallpaper updates" setting decides about samples
  ${EndIf}
FunctionEnd

; /UPDATE: the app closed itself for this setup, so it is started again whether or not the update worked.
Function .onInstSuccess
  ${If} $Relaunch == 1
    Exec '"$INSTDIR\${APP_EXE}" --tray'
  ${EndIf}
FunctionEnd

Function .onInstFailed
  ${If} $Relaunch == 1
  ${AndIf} ${FileExists} "$INSTDIR\${APP_EXE}"
    Exec '"$INSTDIR\${APP_EXE}" --tray'
  ${EndIf}
FunctionEnd

Function SkipWhenUpdating
  ${If} $Existing != ""
    Abort                       ; updates stay in the existing folder
  ${EndIf}
FunctionEnd

Function InstallTypePage
  !insertmacro MUI_HEADER_TEXT "Installation Type" "Choose how ${APP_NAME} sets up your wallpaper library."
  nsDialogs::Create 1018
  Pop $0
  ${If} $0 == error
    Abort
  ${EndIf}

  StrCpy $hKeep ""
  StrCpy $1 0                   ; top of the next option, in dialog units
  ${If} $Existing != ""
    ${NSD_CreateRadioButton} 0 0 100% 12u "&Update and keep my library (recommended)"
    Pop $hKeep
    ${NSD_AddStyle} $hKeep ${WS_GROUP}
    ${NSD_CreateLabel} 13u 12u -13u 16u "Keeps your wallpapers, library and settings."
    Pop $0
    StrCpy $1 30
  ${EndIf}

  ${NSD_CreateRadioButton} 0 $1u 100% 12u "&Default installation"
  Pop $hDefault
  ${If} $hKeep == ""
    ${NSD_AddStyle} $hDefault ${WS_GROUP}
  ${EndIf}
  IntOp $2 $1 + 12
  ${NSD_CreateLabel} 13u $2u -13u 16u "Includes sample wallpapers and imports your Lively Wallpaper library."
  Pop $0

  IntOp $2 $1 + 30
  ${NSD_CreateRadioButton} 0 $2u 100% 12u "&Clean installation"
  Pop $hClean
  IntOp $2 $1 + 42
  ${NSD_CreateLabel} 13u $2u -13u 16u "Starts with an empty library."
  Pop $0

  IntOp $2 $1 + 62
  ${NSD_CreateGroupBox} 0 $2u 100% 46u "Additional tasks"
  Pop $0
  IntOp $2 $1 + 74
  ${NSD_CreateCheckbox} 10u $2u -20u 12u "Start ${APP_NAME} when I sign in to Windows"
  Pop $hStartup
  ${NSD_AddStyle} $hStartup ${WS_GROUP}
  IntOp $2 $1 + 90
  ${NSD_CreateCheckbox} 10u $2u -20u 12u "Create a desktop &shortcut"
  Pop $hDesktop

  ${If} $InstMode == "keep"
    ${NSD_Check} $hKeep
  ${ElseIf} $InstMode == "clean"
    ${NSD_Check} $hClean
  ${Else}
    ${NSD_Check} $hDefault
  ${EndIf}
  ${If} $OptStartup == 1
    ${NSD_Check} $hStartup
  ${EndIf}
  ${If} $OptDesktop == 1
    ${NSD_Check} $hDesktop
  ${EndIf}
  nsDialogs::Show
FunctionEnd

Function InstallTypeLeave
  StrCpy $InstMode "default"
  ${NSD_GetState} $hClean $0
  ${If} $0 == ${BST_CHECKED}
    StrCpy $InstMode "clean"
  ${EndIf}
  ${If} $hKeep != ""
    ${NSD_GetState} $hKeep $0
    ${If} $0 == ${BST_CHECKED}
      StrCpy $InstMode "keep"
    ${EndIf}
  ${EndIf}
  ${NSD_GetState} $hStartup $OptStartup
  ${NSD_GetState} $hDesktop $OptDesktop
FunctionEnd

Function OptionsPage
  !insertmacro MUI_HEADER_TEXT "Optional Features" "Choose additional features for ${APP_NAME}."
  nsDialogs::Create 1018
  Pop $0
  ${If} $0 == error
    Abort
  ${EndIf}
  StrCpy $1 0                   ; top of the next option, in dialog units
  StrCpy $hSamples ""
  StrCpy $SamplesStale 0
  ${If} $InstMode == "keep"
    Push $Existing
    Call CheckSamples
  ${EndIf}
  ${If} $InstMode == "default"  ; an update offers it only when its samples changed; a clean installation never
    ${NSD_CreateCheckbox} 0 0 100% 12u "&Sample wallpapers (recommended)"
    Pop $hSamples
    ${NSD_CreateLabel} 13u 13u -13u 16u "Downloads more sample wallpapers (about ${SAMPLES_DL_MB} MB, ${SAMPLES_MB} MB on disk)."
    Pop $0
  ${ElseIf} $SamplesStale == 1
    ${NSD_CreateCheckbox} 0 0 100% 12u "&Update the sample wallpapers (recommended)"
    Pop $hSamples
    ${NSD_CreateLabel} 13u 13u -13u 16u "The sample wallpapers have changed. Downloads about ${SAMPLES_DL_MB} MB; your library stays as it is."
    Pop $0
  ${EndIf}
  ${If} $hSamples != ""
    ${If} $OptSamples == 1
      ${NSD_Check} $hSamples
    ${EndIf}
    StrCpy $1 32
  ${EndIf}
  ${NSD_CreateCheckbox} 0 $1u 100% 12u "&Video import from web links (recommended)"
  Pop $hUrl
  IntOp $2 $1 + 13
  ${NSD_CreateLabel} 13u $2u -13u 32u "Import videos from YouTube and other sites. Downloads yt-dlp and QuickJS-NG (about 20 MB)."
  Pop $0
  ${If} $OptUrl == 1
    ${NSD_Check} $hUrl
  ${EndIf}
  ${If} $VcNeeded == 1                                ; only asked when this PC lacks the runtime
    IntOp $2 $1 + 49
    ${NSD_CreateCheckbox} 0 $2u 100% 12u "Install the &Microsoft Visual C++ Redistributable"
    Pop $hVc
    IntOp $2 $1 + 62
    ${NSD_CreateLabel} 13u $2u -13u 46u "Needed by Make wallpaper cooler. Downloads about 25 MB from Microsoft; Windows asks for administrator permission."
    Pop $0
    ${If} $OptVc == 1
      ${NSD_Check} $hVc
    ${EndIf}
  ${EndIf}
  nsDialogs::Show
FunctionEnd

Function OptionsLeave
  ${If} $hSamples != ""
    ${NSD_GetState} $hSamples $OptSamples
  ${EndIf}
  ${NSD_GetState} $hUrl $OptUrl
  ${If} $VcNeeded == 1
    ${NSD_GetState} $hVc $OptVc
  ${EndIf}
  Call SetDownloadSizes
FunctionEnd

; samples\ (Singularity, Koi Pond, Aurora and the downloaded samples, with subfolders) goes as a whole; the Aurora check keeps
; RMDir /r away from an unrelated "samples" folder in a hand-picked install folder.
!macro RemoveSamples
  ${If} ${FileExists} "$INSTDIR\samples\Aurora\index.html"
  ${OrIf} ${FileExists} "$INSTDIR\samples\Aurora\aurora.exe"
    RMDir /r "$INSTDIR\samples"
  ${EndIf}
!macroend

; One of setup's own samples, a Bare program now (src/common/sample_apps.h). Its page before goes whole; a copy a
; wallpaper still runs can't be overwritten but can be renamed (<exe>.old: the app removes it at its next start).
; The app moves the page's library entries, settings and all, to the program (library_migrate_samples).
!macro BundledSample NAME EXE
  ${If} ${FileExists} "$INSTDIR\samples\${NAME}\index.html"
    RMDir /r "$INSTDIR\samples\${NAME}"
  ${EndIf}
  Delete "$INSTDIR\samples\${NAME}\${EXE}.old"
  Rename "$INSTDIR\samples\${NAME}\${EXE}" "$INSTDIR\samples\${NAME}\${EXE}.old"
  SetOutPath "$INSTDIR\samples\${NAME}"
  File /r "${STAGE}\samples\${NAME}\*.*"
  ${If} ${FileExists} "$INSTDIR\samples\${NAME}\${EXE}"
    Delete "$INSTDIR\samples\${NAME}\${EXE}.old"
  ${Else}                               ; the new copy didn't land (locked, blocked): keep the old one, never none
    Rename "$INSTDIR\samples\${NAME}\${EXE}.old" "$INSTDIR\samples\${NAME}\${EXE}"
  ${EndIf}
!macroend

; ------------------------------------------------------------------ install
Section "Install"
  SetShellVarContext current
  !insertmacro StopScreenPlus

  SetOutPath "$INSTDIR"
  File "${STAGE}\${APP_EXE}"
  File "${STAGE}\ScreenPlus.com"                       ; terminal companion: `screenplus <command>`
!ifdef BARE_UI
  File "${STAGE}\screenplus-bare-ui.exe"
!else
  Delete "$INSTDIR\screenplus-bare-ui.exe"              ; an older install's: never left to open in place of this one
!endif
  File "${STAGE}\ScreenPlus.scr"                       ; screensaver: a copy of the app Windows starts with /s, /p, /c
  File "${STAGE}\avcodec-*.dll"
  File "${STAGE}\avformat-*.dll"
  File "${STAGE}\avutil-*.dll"
  File "${STAGE}\swresample-*.dll"
  File "${STAGE}\swscale-*.dll"
  SetOutPath "$INSTDIR\licenses"
  File "${STAGE}\licenses\*.*"

  ${If} $InstMode == "clean"
    !insertmacro RemoveSamples          ; downloaded ones too
  ${ElseIf} $InstMode == "keep"
  ${AndIfNot} ${FileExists} "$INSTDIR\samples\Aurora\index.html"
  ${AndIfNot} ${FileExists} "$INSTDIR\samples\Aurora\aurora.exe"
    ; updating an earlier clean installation: still no sample
  ${Else}
    !insertmacro BundledSample Aurora aurora.exe   ; the other samples are an optional download (section -Samples)
    ${If} $InstMode != "keep"           ; Singularity: every default installation, never added by an update
    ${OrIf} ${FileExists} "$INSTDIR\samples\Singularity\*.*"
      !insertmacro BundledSample Singularity singularity.exe
    ${EndIf}
    ${If} $InstMode != "keep"           ; Koi Pond: the same
    ${OrIf} ${FileExists} "$INSTDIR\samples\KoiPond\*.*"
      !insertmacro BundledSample KoiPond koi.exe
    ${EndIf}
  ${EndIf}

  SetOutPath "$INSTDIR"
  nsExec::Exec '"$INSTDIR\ScreenPlus.com" path add --quiet'   ; `screenplus` in new terminals
  Pop $0
  WriteUninstaller "$INSTDIR\uninstall.exe"
  CreateShortcut "$SMPROGRAMS\${APP_NAME}.lnk" "$INSTDIR\${APP_EXE}"
  ${If} $OptDesktop == 1
    CreateShortcut "$DESKTOP\${APP_NAME}.lnk" "$INSTDIR\${APP_EXE}"
  ${Else}
    Delete "$DESKTOP\${APP_NAME}.lnk"
  ${EndIf}

  ; Start with Windows, as the app's own setting does it: a logon task (the Run entry if that fails).
  DeleteRegValue HKCU "${RUN_KEY}" "Screen+"          ; written by the 1.0.0 setup
  ${If} $OptStartup == 1
    nsExec::Exec '"$INSTDIR\ScreenPlus.com" startup on'
  ${Else}
    nsExec::Exec '"$INSTDIR\ScreenPlus.com" startup off'
  ${EndIf}
  Pop $0

  ${If} $InstMode == "keep"
    DeleteRegValue HKCU "${APP_KEY}" "SetupMode"        ; nothing for the app to change
  ${Else}
    WriteRegStr HKCU "${APP_KEY}" "SetupMode" $InstMode
  ${EndIf}

  ; A copy still running from another folder (e.g. a portable build) would stop the new version
  ; from starting; the new executable forwards --exit to whichever instance is running.
  nsExec::Exec '"$INSTDIR\${APP_EXE}" --exit'
  Pop $0
  !insertmacro WaitForExit

  WriteRegStr HKCU "${UNINST_KEY}" "DisplayName" "${APP_NAME}"
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINST_KEY}" "Publisher" "Screen+ contributors"
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\${APP_EXE}"
  WriteRegStr HKCU "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINST_KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKCU "${UNINST_KEY}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoRepair" 1
  WriteRegStr HKCU "Software\Classes\.spf" "" "ScreenPlus.WallpaperFile"
  WriteRegStr HKCU "Software\Classes\.spp" "" "ScreenPlus.Playlist"
  WriteRegStr HKCU "Software\Classes\ScreenPlus.WallpaperFile" "" "Screen+ wallpaper file"
  WriteRegStr HKCU "Software\Classes\ScreenPlus.WallpaperFile\DefaultIcon" "" '"$INSTDIR\${APP_EXE}",-2'
  WriteRegStr HKCU "Software\Classes\ScreenPlus.WallpaperFile\shell\open\command" "" '"$INSTDIR\${APP_EXE}" --import "%1"'
  WriteRegStr HKCU "Software\Classes\ScreenPlus.Playlist" "" "Screen+ playlist"
  WriteRegStr HKCU "Software\Classes\ScreenPlus.Playlist\DefaultIcon" "" '"$INSTDIR\${APP_EXE}",-3'
  WriteRegStr HKCU "Software\Classes\ScreenPlus.Playlist\shell\open\command" "" '"$INSTDIR\${APP_EXE}" --import "%1"'
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  WriteRegDWORD HKCU "${UNINST_KEY}" "EstimatedSize" $0
SectionEnd

; Optional feature: video import from web links. The tools are downloaded here, not embedded.
Section "-UrlImport" SecUrl
  ${If} $OptUrl == 1
    DetailPrint "Downloading yt-dlp and QuickJS-NG..."
    nsExec::ExecToLog '"$INSTDIR\ScreenPlus.com" tools install'
    Pop $0
    ${If} $0 != 0
      DetailPrint "Download failed; ${APP_NAME} tries again when you import a link."
    ${EndIf}
  ${Else}
    nsExec::Exec '"$INSTDIR\ScreenPlus.com" tools remove --quiet'
    Pop $0
  ${EndIf}
  WriteRegDWORD HKCU "${APP_KEY}" "UrlImport" $OptUrl   ; read once by the app: shows or hides its link button
SectionEnd

; Optional: every sample wallpaper (setup's three too, for an install that lacks them), downloaded from this release on GitHub (not embedded).
; An update downloads them only over older downloaded ones, when ticked; auto update (/UPDATE) leaves them to the app.
Section "-Samples" SecSamples
  StrCpy $SamplesStale 0
  ${If} $InstMode == "default"
    StrCpy $SamplesStale 1                            ; a new installation: every sample is new
  ${ElseIf} $InstMode == "keep"
    Push $INSTDIR
    Call CheckSamples
  ${EndIf}
  ${If} $OptSamples == 1
  ${AndIf} $SamplesStale == 1
    DetailPrint "Downloading sample wallpapers..."
    nsExec::ExecToLog '"$INSTDIR\ScreenPlus.com" samples install'
    Pop $0
    ${If} $0 != 0
      DetailPrint "Download failed. Run screenplus samples install to try again."
    ${EndIf}
  ${EndIf}
SectionEnd

; Optional prerequisite of Make wallpaper cooler: Microsoft's Visual C++ runtime, downloaded here (not embedded).
Section "-VcRuntime"
  ${If} $OptVc == 1
    DetailPrint "Installing the Microsoft Visual C++ Redistributable..."
    nsExec::ExecToLog '"$INSTDIR\ScreenPlus.com" vcredist install'
    Pop $0
    ${If} $0 != 0
      DetailPrint "Not installed. Run screenplus vcredist install to try again."
    ${EndIf}
  ${EndIf}
SectionEnd

; The directory page's "Space required": downloads count only when they are chosen (after the sections: it names them).
Function SetDownloadSizes
  StrCpy $0 0
  ${If} $InstMode == "default"
  ${AndIf} $OptSamples == 1
    StrCpy $0 ${SAMPLES_KB}
  ${EndIf}
  SectionSetSize ${SecSamples} $0
  StrCpy $0 0
  ${If} $OptUrl == 1
    StrCpy $0 ${URL_TOOLS_KB}
  ${EndIf}
  SectionSetSize ${SecUrl} $0
FunctionEnd

; ------------------------------------------------------------------ uninstall
Section "Uninstall"
  SetShellVarContext current
  !insertmacro StopScreenPlus

  nsExec::Exec '"$INSTDIR\ScreenPlus.com" path remove --quiet'
  Pop $0
  nsExec::Exec '"$INSTDIR\ScreenPlus.com" screensaver off'   ; only when Screen+ is the Windows screensaver
  Pop $0
  nsExec::Exec '"$INSTDIR\ScreenPlus.com" startup off'       ; the logon task
  Pop $0
  Delete "$INSTDIR\${APP_EXE}"
  Delete "$INSTDIR\ScreenPlus.scr"
  Delete "$INSTDIR\ScreenPlus.com"
  Delete "$INSTDIR\screenplus-bare-ui.exe"
  Delete "$INSTDIR\avcodec-*.dll"
  Delete "$INSTDIR\avformat-*.dll"
  Delete "$INSTDIR\avutil-*.dll"
  Delete "$INSTDIR\swresample-*.dll"
  Delete "$INSTDIR\swscale-*.dll"
  Delete "$INSTDIR\licenses\THIRD_PARTY_NOTICES.md"
  Delete "$INSTDIR\licenses\LICENSE"
  Delete "$INSTDIR\licenses\COPYING.LGPLv2.1"
  Delete "$INSTDIR\licenses\BUILDINFO.txt"
  RMDir "$INSTDIR\licenses"
  !insertmacro RemoveSamples
  Delete "$INSTDIR\uninstall.exe"
  RMDir "$INSTDIR"
  Delete "$LOCALAPPDATA\ScreenPlus\tools\yt-dlp.exe"     ; downloaded URL-import tools (not user data)
  Delete "$LOCALAPPDATA\ScreenPlus\tools\qjs.exe"
  Delete "$LOCALAPPDATA\ScreenPlus\tools\*.download"
  RMDir "$LOCALAPPDATA\ScreenPlus\tools"
  Delete "$LOCALAPPDATA\ScreenPlus\depth\model.onnx*"    ; downloaded depth model + ONNX Runtime (not user data)
  Delete "$LOCALAPPDATA\ScreenPlus\depth\ort\*"
  RMDir "$LOCALAPPDATA\ScreenPlus\depth\ort"
  RMDir /r "$LOCALAPPDATA\ScreenPlus\depth\models"       ; the other downloaded models (up to ~1 GB each)
  Delete "$LOCALAPPDATA\ScreenPlus\depth\backend.json"

  Delete "$SMPROGRAMS\${APP_NAME}.lnk"
  Delete "$DESKTOP\${APP_NAME}.lnk"
  DeleteRegValue HKCU "${RUN_KEY}" "ScreenPlus"
  DeleteRegValue HKCU "${RUN_KEY}" "Screen+"
  DeleteRegValue HKCU "${APPROVED_KEY}" "ScreenPlus"
  DeleteRegKey HKCU "${UNINST_KEY}"
  DeleteRegKey HKCU "${APP_KEY}"
  DeleteRegKey HKCU "Software\Classes\ScreenPlus.WallpaperFile"
  DeleteRegKey HKCU "Software\Classes\ScreenPlus.Playlist"
  DeleteRegKey HKCU "Software\Classes\.spf"
  DeleteRegKey HKCU "Software\Classes\.spp"

  MessageBox MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2 "Also remove your ${APP_NAME} settings, library and downloaded wallpapers?$\r$\n$\r$\nYour own wallpaper files are not deleted." /SD IDNO IDNO keep
    RMDir /r "$LOCALAPPDATA\ScreenPlus"
  keep:
SectionEnd
