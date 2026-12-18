Unicode true
Name "OtherApp"
OutFile "${OUT}"
RequestExecutionLevel user
SilentInstall silent
InstallDir "$TEMP\unused"
Section
  SetOutPath $INSTDIR
  WriteUninstaller "$INSTDIR\uninstall.exe"
  FileOpen $0 "$INSTDIR\otherapp.exe" w
  FileWrite $0 "other"
  FileClose $0
  CreateDirectory "$INSTDIR\mydata"
  FileOpen $0 "$INSTDIR\mydata\important.txt" w
  FileWrite $0 "keep me"
  FileClose $0
SectionEnd
Section "Uninstall"
  Delete "$INSTDIR\otherapp.exe"
  RMDir /r "$INSTDIR\mydata"
  Delete "$INSTDIR\uninstall.exe"
  RMDir "$INSTDIR"
SectionEnd
