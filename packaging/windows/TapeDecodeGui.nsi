; Jonas's Tape-decode GUI Windows installer (NSIS 3.x, Modern UI 2).
; Built by scripts\package-windows.ps1, which passes these defines:
;   VERSION       e.g. 0.1.0
;   VERSION_NUM   four-part, e.g. 0.1.0.0
;   ARCH          x64 or arm64 (the Windows the installer accepts)
;   STAGE         the folder to install: tape-decode-gui.exe, ffmpeg.exe, Qt and MSYS2 DLLs, plugins
;   LICENSE_FILE  the licence text with CRLF line endings
;   OUTFILE       output setup .exe
;   UNINSTALL_LIST  .nsh with the Delete / RMDir lines for exactly the installed files
;   ICON_FILE     (optional) .ico for the installer and the uninstaller
;
; NSIS makes 32-bit installers, so this runs under WOW64: the file-system redirection is
; switched off in .onInit and the registry view is set to 64-bit.

Unicode true
ManifestDPIAware true
SetCompressor /SOLID lzma
SetCompressorDictSize 32

!ifndef VERSION
  !error "VERSION is not defined (run scripts\package-windows.ps1)"
!endif
!ifndef UNINSTALL_LIST
  !error "UNINSTALL_LIST is not defined (run scripts\package-windows.ps1)"
!endif
!ifndef ARCH
  !define ARCH "x64"
!endif

!define APP_NAME      "Jonas's Tape-decode GUI"
; The install folder keeps the old product name, so upgrades go into the same folder.
!define APP_DIR       "Tape Decode GUI"
!define APP_PUBLISHER "Tape-decode GUI contributors"
!define APP_URL       "https://github.com/JonasCz/tape-decode-rs-gui"
!define APP_EXE       "tape-decode-gui.exe"
!define PROG_ID       "TapeDecodeGui.Project"
!define UNINST_KEY    "Software\Microsoft\Windows\CurrentVersion\Uninstall\TapeDecodeGui"

Name "${APP_NAME} ${VERSION}"
OutFile "${OUTFILE}"
InstallDir "$PROGRAMFILES64\${APP_DIR}"
RequestExecutionLevel admin
BrandingText "${APP_NAME} ${VERSION}"
ShowInstDetails show
ShowUninstDetails show

VIProductVersion "${VERSION_NUM}"
VIAddVersionKey "ProductName"     "${APP_NAME}"
VIAddVersionKey "ProductVersion"  "${VERSION}"
VIAddVersionKey "FileVersion"     "${VERSION}"
VIAddVersionKey "CompanyName"     "${APP_PUBLISHER}"
VIAddVersionKey "LegalCopyright"  "GPL-3.0-or-later"
VIAddVersionKey "FileDescription" "${APP_NAME} setup"

!include "MUI2.nsh"
!include "x64.nsh"
!include "LogicLib.nsh"
!include "FileFunc.nsh"
!include "WinVer.nsh"

!insertmacro GetSize

; --- Modern UI ----------------------------------------------------------------------
!ifdef ICON_FILE
  !define MUI_ICON   "${ICON_FILE}"
  !define MUI_UNICON "${ICON_FILE}"
!endif
!define MUI_ABORTWARNING
!define MUI_UNABORTWARNING

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${LICENSE_FILE}"
!define MUI_PAGE_CUSTOMFUNCTION_LEAVE DirLeave
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_TEXT "Start ${APP_NAME}"
!define MUI_FINISHPAGE_RUN_FUNCTION LaunchApp
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

; --- helpers ------------------------------------------------------------------------

; Start the app as the normal user, not elevated like this installer.
Function LaunchApp
  Exec '"$WINDIR\explorer.exe" "$INSTDIR\${APP_EXE}"'
FunctionEnd

; The installation always goes into a "...\Tape Decode GUI" folder (APP_DIR) (append it if the user picked
; something else), so it never shares a folder with other programs' files.
Function NormalizeInstDir
  StrLen $1 "${APP_DIR}"
  IntOp $1 0 - $1
  StrCpy $0 $INSTDIR "" $1
  ${If} $0 != "${APP_DIR}"
    StrCpy $INSTDIR "$INSTDIR\${APP_DIR}"
  ${EndIf}
FunctionEnd

Function DirLeave
  Call NormalizeInstDir
FunctionEnd

; Remove an earlier installation (files, shortcuts, uninstall entry) before installing this one.
Function UninstallPrevious
  ReadRegStr $R0 HKLM "${UNINST_KEY}" "InstallLocation"
  ${If} $R0 == ""
    Return
  ${EndIf}
  ${IfNot} ${FileExists} "$R0\uninstall.exe"
    Return
  ${EndIf}
  DetailPrint "Removing the previous version in $R0 ..."
  CopyFiles /SILENT "$R0\uninstall.exe" "$TEMP\tape-decode-gui-uninst.exe"
  ExecWait '"$TEMP\tape-decode-gui-uninst.exe" /S _?=$R0' $R1
  Delete "$TEMP\tape-decode-gui-uninst.exe"
  Delete "$R0\uninstall.exe"
  RMDir "$R0"
FunctionEnd

; --- init ---------------------------------------------------------------------------

Function .onInit
!if "${ARCH}" == "arm64"
  ${IfNot} ${IsNativeARM64}
    MessageBox MB_OK|MB_ICONSTOP "This is the ${APP_NAME} setup for Windows on Arm (ARM64). On an Intel/AMD PC use the x86_64 setup."
    Abort
  ${EndIf}
!else
  ${IfNot} ${IsNativeAMD64}
    MessageBox MB_OK|MB_ICONSTOP "${APP_NAME} needs 64-bit Windows on an Intel/AMD processor. On Windows on Arm use the arm64 setup."
    Abort
  ${EndIf}
!endif
  ${IfNot} ${AtLeastWin10}
    MessageBox MB_OK|MB_ICONSTOP "${APP_NAME} needs Windows 10 or later."
    Abort
  ${EndIf}
  ${DisableX64FSRedirection}
  SetRegView 64
  SetShellVarContext all

  ; upgrade: default to the folder of the existing installation
  ReadRegStr $0 HKLM "${UNINST_KEY}" "InstallLocation"
  ${If} $0 != ""
    ${If} $INSTDIR == "$PROGRAMFILES64\${APP_DIR}"
      StrCpy $INSTDIR $0
    ${EndIf}
  ${EndIf}
FunctionEnd

; --- sections -----------------------------------------------------------------------

Section "${APP_NAME} (required)" SecMain
  SectionIn RO
  Call NormalizeInstDir
  Call UninstallPrevious

  SetOutPath "$INSTDIR"
  File /r "${STAGE}\*.*"

  WriteUninstaller "$INSTDIR\uninstall.exe"

  ; Add/Remove Programs
  WriteRegStr   HKLM "${UNINST_KEY}" "DisplayName"          "${APP_NAME}"
  WriteRegStr   HKLM "${UNINST_KEY}" "DisplayVersion"       "${VERSION}"
  WriteRegStr   HKLM "${UNINST_KEY}" "Publisher"            "${APP_PUBLISHER}"
  WriteRegStr   HKLM "${UNINST_KEY}" "DisplayIcon"          "$INSTDIR\${APP_EXE}"
  WriteRegStr   HKLM "${UNINST_KEY}" "InstallLocation"      "$INSTDIR"
  WriteRegStr   HKLM "${UNINST_KEY}" "UninstallString"      '"$INSTDIR\uninstall.exe"'
  WriteRegStr   HKLM "${UNINST_KEY}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
  WriteRegStr   HKLM "${UNINST_KEY}" "URLInfoAbout"         "${APP_URL}"
  WriteRegDWORD HKLM "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKLM "${UNINST_KEY}" "NoRepair" 1
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  IntFmt $0 "0x%08X" $0
  WriteRegDWORD HKLM "${UNINST_KEY}" "EstimatedSize" "$0"
SectionEnd

Section "Start menu shortcuts" SecStartMenu
  CreateDirectory "$SMPROGRAMS\${APP_NAME}"
  CreateShortcut "$SMPROGRAMS\${APP_NAME}\${APP_NAME}.lnk" "$INSTDIR\${APP_EXE}" "" "$INSTDIR\${APP_EXE}" 0
  CreateShortcut "$SMPROGRAMS\${APP_NAME}\Uninstall ${APP_NAME}.lnk" "$INSTDIR\uninstall.exe"
SectionEnd

Section /o "Desktop shortcut" SecDesktop
  CreateShortcut "$DESKTOP\${APP_NAME}.lnk" "$INSTDIR\${APP_EXE}" "" "$INSTDIR\${APP_EXE}" 0
SectionEnd

Section "Open .tdproj project files with ${APP_NAME}" SecAssoc
  WriteRegStr HKCR ".tdproj" "" "${PROG_ID}"
  WriteRegStr HKCR "${PROG_ID}" "" "${APP_NAME} project"
  WriteRegStr HKCR "${PROG_ID}\DefaultIcon" "" "$INSTDIR\${APP_EXE},0"
  WriteRegStr HKCR "${PROG_ID}\shell\open\command" "" '"$INSTDIR\${APP_EXE}" "%1"'
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
SectionEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecMain}      "The ${APP_NAME} program with ffmpeg and the libraries it needs."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecStartMenu} "Start menu entries for ${APP_NAME} and its uninstaller."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDesktop}   "A shortcut to ${APP_NAME} on the desktop."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecAssoc}     "Double-clicking a .tdproj project file opens it in ${APP_NAME}."
!insertmacro MUI_FUNCTION_DESCRIPTION_END

; --- uninstaller --------------------------------------------------------------------

Function un.onInit
  ${DisableX64FSRedirection}
  SetRegView 64
  SetShellVarContext all
FunctionEnd

Section "Uninstall"
  Delete "$SMPROGRAMS\${APP_NAME}\${APP_NAME}.lnk"
  Delete "$SMPROGRAMS\${APP_NAME}\Uninstall ${APP_NAME}.lnk"
  RMDir  "$SMPROGRAMS\${APP_NAME}"
  Delete "$DESKTOP\${APP_NAME}.lnk"

  ; the file association, only when it still points at this installation
  ReadRegStr $0 HKCR "${PROG_ID}\shell\open\command" ""
  ${If} $0 != ""
    DeleteRegKey HKCR "${PROG_ID}"
    ReadRegStr $1 HKCR ".tdproj" ""
    ${If} $1 == "${PROG_ID}"
      DeleteRegKey HKCR ".tdproj"
    ${EndIf}
    System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
  ${EndIf}

  DeleteRegKey HKLM "${UNINST_KEY}"

  ; Only the files the installer put down (a generated list, scripts\package-windows.ps1) and the
  ; folders that end up empty: the user may have put other files in that folder.
  SetOutPath "$TEMP"
  !include "${UNINSTALL_LIST}"
  RMDir "$INSTDIR"
SectionEnd
