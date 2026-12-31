; Windows installer for the player folder (docs/releasing.md, "Windows installer").
;
; Built by tools/release/build_installer.py, which passes these defines:
;   VERSION      the release version of the player folder, as Revised Launcher.exe carries it (0.3.15, 0.3.15-preview.4)
;   VIVERSION    the same as four numbers for the version resource (0.3.15.0)
;   PAYLOAD      wildcard of the extracted player folder
;   FILES_NSH    generated include: the uninstall list and, for a signed release, the uninstaller signing command
;   OUTFILE      the setup .exe to write
;   SIZE_KB      installed size for Add or remove programs
;   ICON         the Revised icon
;
; Per user, no elevation. The install folder is an ordinary player folder, so the launcher updates it exactly as it
; updates an unzipped one (updates\ inside it). Settings, saves and profiles live under %APPDATA% and are never part
; of the install.

Unicode true
!include "MUI2.nsh"
!include "FileFunc.nsh"
!include "LogicLib.nsh"
!include "Sections.nsh"
!include "x64.nsh"

!define APP "EaW Revised"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APP}"
!define DESCRIPTION "Choose mods and play Empire at War Revised"
; Written by this setup next to uninstall.exe. A folder is this setup's own only when the marker is there, the registry
; entry of this account names the folder, and uninstall.exe exists: never run an uninstall.exe on the strength of its name.
!define MARKER "eawr-setup.marker"

Name "${APP}"
OutFile "${OUTFILE}"
InstallDir "$LOCALAPPDATA\Programs\${APP}"
RequestExecutionLevel user
; zlib only: the whole installer stub is then under the zlib/libpng licence.
SetCompressor zlib
ManifestDPIAware true
BrandingText "${APP} ${VERSION}"

VIProductVersion "${VIVERSION}"
VIAddVersionKey /LANG=1033 "ProductName" "${APP}"
VIAddVersionKey /LANG=1033 "FileDescription" "${APP} setup"
VIAddVersionKey /LANG=1033 "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=1033 "ProductVersion" "${VERSION}"
VIAddVersionKey /LANG=1033 "CompanyName" "${APP}"
VIAddVersionKey /LANG=1033 "LegalCopyright" "See LICENSE in the installed folder"

!include "${FILES_NSH}"

!define MUI_ICON "${ICON}"
!define MUI_UNICON "${ICON}"
!define MUI_ABORTWARNING
; The wide component list, for both programs: the uninstaller's data box must be readable in full.
!define MUI_COMPONENTSPAGE_SMALLDESC
!define MUI_WELCOMEPAGE_TEXT "This installs ${APP} ${VERSION} for your Windows account. No administrator rights are needed.$\r$\n$\r$\nYou need your own copy of Star Wars: Empire at War - Forces of Corruption.$\r$\n$\r$\nThe launcher updates the installed game itself, as the zip download does."
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_TEXT "Start ${APP}"
!define MUI_FINISHPAGE_RUN_FUNCTION StartApp

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!define MUI_UNCONFIRMPAGE_TEXT_TOP "${APP} is removed from the folder below. Your settings, saved games, replays, profiles and mods are kept."
!insertmacro MUI_UNPAGE_CONFIRM
!define MUI_COMPONENTSPAGE_TEXT_TOP "Your data is kept unless you tick the box. Ticking it also deletes the saves and settings of a portable copy on this PC. Mods are never removed."
!insertmacro MUI_UNPAGE_COMPONENTS
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

Var Upgrading

Function StartApp
  SetOutPath "$INSTDIR"
  Exec '"$INSTDIR\Revised Launcher.exe"'
FunctionEnd

; A running program cannot be opened for writing; $R9 becomes 1 when `File` exists and is in use.
!macro PROBE File
  ${If} ${FileExists} "${File}"
    ClearErrors
    FileOpen $R8 "${File}" a
    ${If} ${Errors}
      StrCpy $R9 1
    ${Else}
      FileClose $R8
    ${EndIf}
  ${EndIf}
!macroend

; The programs that keep a player folder open: the native launcher, the engine, the mods service, the load check.
!macro PROBE_FUNCTIONS UN
Function ${UN}ProbeFolder
  ; $R7 = player folder
  !insertmacro PROBE "$R7\EAWR.exe"
  !insertmacro PROBE "$R7\eawr_mods_service.exe"
  !insertmacro PROBE "$R7\eawr_loadcheck.exe"
  FindFirst $R6 $R5 "$R7\godot\*.exe"
  ${DoWhile} $R5 != ""
    !insertmacro PROBE "$R7\godot\$R5"
    FindNext $R6 $R5
  ${Loop}
  FindClose $R6
FunctionEnd

; Also the versions the launcher installed under updates\: a running game is usually one of those.
Function ${UN}WaitUntilClosed
  ${Do}
    StrCpy $R9 0
    StrCpy $R7 "$INSTDIR"
    Call ${UN}ProbeFolder
    FindFirst $R4 $R3 "$INSTDIR\updates\versions\*"
    ${DoWhile} $R3 != ""
      ${If} $R3 != "."
      ${AndIf} $R3 != ".."
        StrCpy $R7 "$INSTDIR\updates\versions\$R3"
        Call ${UN}ProbeFolder
      ${EndIf}
      FindNext $R4 $R3
    ${Loop}
    FindClose $R4
    ${If} $R9 == 0
      ${ExitDo}
    ${EndIf}
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "${APP} is running. Close the game and the launcher, then try again." /SD IDCANCEL IDRETRY again
    SetErrorLevel 2
    Quit
    again:
  ${Loop}
FunctionEnd
!macroend

!insertmacro PROBE_FUNCTIONS ""
!insertmacro PROBE_FUNCTIONS "un."

; Pushes 1 when $INSTDIR holds an installation made by this setup for this account, else 0.
Function IsOurInstall
  Push $R0
  ReadRegStr $R0 HKCU "${UNINSTALL_KEY}" "InstallLocation"
  ${If} $R0 == "$INSTDIR"
  ${AndIf} ${FileExists} "$INSTDIR\${MARKER}"
  ${AndIf} ${FileExists} "$INSTDIR\uninstall.exe"
    StrCpy $R0 1
  ${Else}
    StrCpy $R0 0
  ${EndIf}
  Exch $R0
FunctionEnd

Section "${APP} (required)" SecGame
  SectionIn RO
  Call WaitUntilClosed
  Call IsOurInstall
  Pop $0
  ${If} $0 == 1
    ; Remove the previous program files (its own list); updates\, shortcuts and the entry stay.
    ClearErrors
    ExecWait '"$INSTDIR\uninstall.exe" /S /UPGRADE _?=$INSTDIR' $0
    ${If} ${Errors}
    ${OrIf} $0 != 0
      MessageBox MB_OK|MB_ICONSTOP "The previous installation could not be removed. Close ${APP} and try again." /SD IDOK
      SetErrorLevel 4
      Abort
    ${EndIf}
  ${EndIf}
  SetOutPath "$INSTDIR"
  ; Written first (with the marker and the entry), so an interrupted installation can be removed or installed over.
  WriteUninstaller "$INSTDIR\uninstall.exe"
  FileOpen $0 "$INSTDIR\${MARKER}" w
  FileWrite $0 "${APP} ${VERSION}$\r$\n"
  FileClose $0
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "${APP}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "Publisher" "${APP}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\EAWR.exe,0"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKCU "${UNINSTALL_KEY}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "EstimatedSize" ${SIZE_KB}
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
  ClearErrors
  File /r "${PAYLOAD}"
  ${If} ${Errors}
    MessageBox MB_OK|MB_ICONSTOP "Not every file could be written to $INSTDIR." /SD IDOK
    SetErrorLevel 5
    Abort
  ${EndIf}

  SetOutPath "$INSTDIR"
  CreateShortCut "$SMPROGRAMS\${APP}.lnk" "$INSTDIR\Revised Launcher.exe" "" "$INSTDIR\EAWR.exe" 0 SW_SHOWNORMAL "" "${DESCRIPTION}"
SectionEnd

Section /o "Desktop shortcut" SecDesktop
  SetOutPath "$INSTDIR"
  CreateShortCut "$DESKTOP\${APP}.lnk" "$INSTDIR\Revised Launcher.exe" "" "$INSTDIR\EAWR.exe" 0 SW_SHOWNORMAL "" "${DESCRIPTION}"
SectionEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecGame} "The game, the launcher and a Start menu entry."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDesktop} "A shortcut on the desktop."
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_OK|MB_ICONSTOP "${APP} needs 64-bit Windows." /SD IDOK
    SetErrorLevel 3
    Abort
  ${EndIf}
  ; Windows paths stop at 260 characters, and the launcher adds updates\versions\<version>\ below the folder.
  StrLen $0 "$INSTDIR"
  ${If} $0 > ${MAX_INSTDIR}
    MessageBox MB_OK|MB_ICONSTOP "The folder name is too long: ${APP} needs a folder path of at most ${MAX_INSTDIR} characters ($INSTDIR is $0)." /SD IDOK
    SetErrorLevel 3
    Abort
  ${EndIf}
  ; Never write into a folder that holds something else, such as an unzipped portable copy, another program, or an
  ; installation of this setup that is not the one registered for this account (its uninstall.exe is never run).
  Call IsOurInstall
  Pop $0
  ${If} $0 != 1
    ; One account has one entry in Apps and features: a second installation in another folder would share it, and
    ; removing either copy would remove the entry of the other. Refuse while an installation is registered and still there.
    ReadRegStr $1 HKCU "${UNINSTALL_KEY}" "InstallLocation"
    ${If} $1 != ""
    ${AndIf} ${FileExists} "$1\${MARKER}"
    ${AndIf} ${FileExists} "$1\uninstall.exe"
      MessageBox MB_OK|MB_ICONSTOP "${APP} is already installed in $1. Only one installation per Windows account is supported: remove it first (Apps and features), or install over it by choosing that folder, then start the setup again." /SD IDOK
      SetErrorLevel 3
      Abort
    ${EndIf}
    ${DirState} "$INSTDIR" $0
    ${If} $0 == 1
      MessageBox MB_OK|MB_ICONSTOP "$INSTDIR already holds files that are not an installation of ${APP} made by this setup for your account. Choose or empty another folder, or remove the old installation first, then start the setup again." /SD IDOK
      SetErrorLevel 3
      Abort
    ${EndIf}
  ${EndIf}
  ${GetParameters} $0
  ClearErrors
  ${GetOptions} $0 "/DESKTOP" $1
  ${IfNot} ${Errors}
    !insertmacro SelectSection ${SecDesktop}
  ${EndIf}
  ; Installing over an installation keeps the desktop shortcut it has.
  ${If} ${FileExists} "$DESKTOP\${APP}.lnk"
    !insertmacro SelectSection ${SecDesktop}
  ${EndIf}
FunctionEnd

Section "un.${APP}" UnSecGame
  SectionIn RO
  Call un.WaitUntilClosed
  ; What this installer wrote, file by file (generated list).
  !insertmacro EAWR_DELETE_FILES
  ; Folders only the game and the launcher write into.
  RMDir /r "$INSTDIR\project\.godot"
  RMDir /r "$INSTDIR\launcher\.godot"
  RMDir /r "$INSTDIR\launcher\handover"
  ${If} $Upgrading != 1
    ; The versions the launcher downloaded are program files too.
    RMDir /r "$INSTDIR\updates"
    ; The engine copy that every version starts the game from (apps/launcher/src/engine_home.hpp). A portable copy on this
    ; PC makes it again at its next start; one that is in use stays.
    Delete "$LOCALAPPDATA\EaW Revised\engine\EAWR Engine.exe"
    Delete "$LOCALAPPDATA\EaW Revised\engine\engine-*.tmp"
    RMDir "$LOCALAPPDATA\EaW Revised\engine"
    RMDir "$LOCALAPPDATA\EaW Revised"
    Delete "$SMPROGRAMS\${APP}.lnk"
    Delete "$DESKTOP\${APP}.lnk"
    DeleteRegKey HKCU "${UNINSTALL_KEY}"
    Delete "$INSTDIR\uninstall.exe"
    Delete "$INSTDIR\${MARKER}"
  ${EndIf}
  ; Non-recursive: a folder with anything else in it stays.
  !insertmacro EAWR_DELETE_FOLDERS
  ${If} $Upgrading != 1
    RMDir "$INSTDIR"
  ${EndIf}
SectionEnd

Section /o "un.Also delete settings, saves, profiles, replays" UnSecData
  ${If} $Upgrading != 1
    RMDir /r "$APPDATA\Godot\app_userdata\EAWR Viewer"
    RMDir /r "$APPDATA\Godot\app_userdata\EAWR Mods"
  ${EndIf}
SectionEnd

!insertmacro MUI_UNFUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${UnSecGame} "The installed files, the versions the launcher downloaded and the shortcuts."
  !insertmacro MUI_DESCRIPTION_TEXT ${UnSecData} "The game and launcher folders under %APPDATA%\Godot\app_userdata, logs included."
!insertmacro MUI_UNFUNCTION_DESCRIPTION_END

Function un.onInit
  StrCpy $Upgrading 0
  ${GetParameters} $0
  ClearErrors
  ${GetOptions} $0 "/UPGRADE" $1
  ${IfNot} ${Errors}
    StrCpy $Upgrading 1
  ${EndIf}
  ClearErrors
  ${GetOptions} $0 "/REMOVEDATA" $1
  ${IfNot} ${Errors}
    !insertmacro SelectSection ${UnSecData}
  ${EndIf}
FunctionEnd
