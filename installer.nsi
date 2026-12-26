; Per-user installer: no admin rights needed.
Unicode true
!include MUI2.nsh
!define VERSION "0.2.0"
!define UNINST "Software\Microsoft\Windows\CurrentVersion\Uninstall\ScreenPan"

Name "ScreenPan"
OutFile "ScreenPan-Setup.exe"
InstallDir "$LOCALAPPDATA\Programs\ScreenPan"
InstallDirRegKey HKCU "${UNINST}" "InstallLocation"
RequestExecutionLevel user
SetCompressor /SOLID lzma
ManifestDPIAware true
VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "ScreenPan"
VIAddVersionKey "FileDescription" "ScreenPan Setup"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "MIT License"

!define MUI_ICON "res\on.ico"
!define MUI_UNICON "res\off.ico"
!define MUI_FINISHPAGE_RUN "$INSTDIR\ScreenPan.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Open ScreenPan"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

; Ask a running copy to quit, so it can put every app's sound back first.
!macro CloseApp un
Function ${un}CloseApp
  check:
  FindWindow $0 "ScreenPanWindow"
  StrCmp $0 0 done
  SendMessage $0 ${WM_COMMAND} 102 0 /TIMEOUT=5000
  Sleep 800
  FindWindow $0 "ScreenPanWindow"
  StrCmp $0 0 done
  MessageBox MB_RETRYCANCEL|MB_ICONINFORMATION "ScreenPan is still running. Right-click its tray icon, choose Quit, then click Retry." /SD IDCANCEL IDRETRY check
  Abort
  done:
FunctionEnd
!macroend
!insertmacro CloseApp ""
!insertmacro CloseApp "un."

Section
  Call CloseApp
  SetOutPath "$INSTDIR"
  File "ScreenPan.exe"
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  CreateShortcut "$SMPROGRAMS\ScreenPan.lnk" "$INSTDIR\ScreenPan.exe"
  ; If it already starts with Windows, point that at the installed copy.
  ReadRegStr $0 HKCU "Software\Microsoft\Windows\CurrentVersion\Run" "ScreenPan"
  StrCmp $0 "" +2
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Run" "ScreenPan" '"$INSTDIR\ScreenPan.exe" --tray'
  WriteRegStr HKCU "${UNINST}" "DisplayName" "ScreenPan"
  WriteRegStr HKCU "${UNINST}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINST}" "DisplayIcon" "$INSTDIR\ScreenPan.exe"
  WriteRegStr HKCU "${UNINST}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINST}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKCU "${UNINST}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINST}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINST}" "NoRepair" 1
  WriteRegDWORD HKCU "${UNINST}" "EstimatedSize" 500
SectionEnd

Section Uninstall
  Call un.CloseApp
  Delete "$INSTDIR\ScreenPan.exe"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
  Delete "$SMPROGRAMS\ScreenPan.lnk"
  Delete "$APPDATA\ScreenPan\settings.ini"
  RMDir "$APPDATA\ScreenPan"
  DeleteRegValue HKCU "Software\Microsoft\Windows\CurrentVersion\Run" "ScreenPan"
  DeleteRegKey HKCU "${UNINST}"
SectionEnd
