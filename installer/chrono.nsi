; Chrono 2's installer: per user, no administrator. It takes Chrono 1's place: the same folder, the same
; name for the program (chrono-viewer.exe), the same entry in Windows' list of programs and the same file
; types, so whatever Windows already opens with Chrono goes on opening with it. Chrono 1's own data stays.
; Built by tools/bundle.sh. With /DTEST=<name> every key goes under HKCU\Software\<name> and nothing is put
; in the Start menu or told to Windows, to try it without touching the installed Chrono.
Unicode true
ManifestDPIAware true
SetCompressor /SOLID lzma
RequestExecutionLevel user

!define VERSION "2.0.2"
!define EXE "chrono-viewer.exe"
!ifdef TEST
  !define ROOT "Software\${TEST}\"
!else
  !define ROOT ""
!endif
!define UNINSTALL "${ROOT}Software\Microsoft\Windows\CurrentVersion\Uninstall\Chrono"
!define CLASSES "${ROOT}Software\Classes"
!define OWN "${ROOT}Software\UMA Applications\Chrono"

!include MUI2.nsh
!include LogicLib.nsh
!include FileFunc.nsh
!include WinVer.nsh
!include nsDialogs.nsh

Name "Chrono"
BrandingText "UMA Applications"
OutFile "${OUT}"
!ifdef TEST
  InstallDir "$TEMP\${TEST}"
!else
  InstallDir "$LOCALAPPDATA\Chrono"
!endif
InstallDirRegKey HKCU "${OWN}" ""
VIProductVersion "${VERSION}.0"
VIAddVersionKey /LANG=0 "ProductName" "Chrono"
VIAddVersionKey /LANG=0 "CompanyName" "UMA Applications"
VIAddVersionKey /LANG=0 "FileDescription" "Instalador de Chrono"
VIAddVersionKey /LANG=0 "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=0 "ProductVersion" "${VERSION}"
VIAddVersionKey /LANG=0 "LegalCopyright" "UMA Applications"

!define MUI_ICON "..\res\chrono.ico"
!define MUI_UNICON "..\res\chrono.ico"
!define MUI_HEADERIMAGE
!define MUI_HEADERIMAGE_BITMAP "header.bmp"
!define MUI_WELCOMEFINISHPAGE_BITMAP "sidebar.bmp"
!define MUI_ABORTWARNING
!define MUI_ABORTWARNING_TEXT "¿Querés salir sin instalar Chrono?"

!define MUI_WELCOMEPAGE_TITLE "Chrono ${VERSION}"
!define MUI_WELCOMEPAGE_TEXT "Se va a instalar Chrono, el visor de fotos y videos.$\r$\n$\r$\nSi ya tenés una versión anterior, esta la reemplaza."
!insertmacro MUI_PAGE_WELCOME
!define MUI_PAGE_HEADER_TEXT "Carpeta"
!define MUI_PAGE_HEADER_SUBTEXT "Elegí dónde instalar Chrono."
!define MUI_DIRECTORYPAGE_TEXT_TOP "Chrono se instala en esta carpeta. Para usar otra, elegila con Examinar."
!insertmacro MUI_PAGE_DIRECTORY
!define MUI_PAGE_HEADER_TEXT "Instalando"
!define MUI_PAGE_HEADER_SUBTEXT "Chrono se está instalando."
!define MUI_INSTFILESPAGE_FINISHHEADER_TEXT "Listo"
!define MUI_INSTFILESPAGE_FINISHHEADER_SUBTEXT "Chrono quedó instalado."
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_TITLE "Chrono quedó instalado"
!define MUI_FINISHPAGE_TEXT "Ya podés abrir tus fotos y videos con Chrono."
!define MUI_FINISHPAGE_RUN "$INSTDIR\${EXE}"
!define MUI_FINISHPAGE_RUN_TEXT "Abrir Chrono"
!define MUI_FINISHPAGE_SHOWREADME ""
!define MUI_FINISHPAGE_SHOWREADME_TEXT "Crear un acceso directo en el escritorio"
!define MUI_FINISHPAGE_SHOWREADME_FUNCTION DesktopShortcut
!define MUI_FINISHPAGE_SHOWREADME_NOTCHECKED
!insertmacro MUI_PAGE_FINISH

UninstPage custom un.AskPage un.AskLeave
!define MUI_PAGE_HEADER_TEXT "Desinstalando"
!define MUI_PAGE_HEADER_SUBTEXT "Chrono se está quitando de esta computadora."
!define MUI_UNINSTFILESPAGE_FINISHHEADER_TEXT "Listo"
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "Spanish"

; What Chrono opens. The same lists are in src/image.cpp.
!macro EachType DO
  !insertmacro ${DO} "jpg" "Image"
  !insertmacro ${DO} "jpeg" "Image"
  !insertmacro ${DO} "jfif" "Image"
  !insertmacro ${DO} "png" "Image"
  !insertmacro ${DO} "webp" "Image"
  !insertmacro ${DO} "gif" "Image"
  !insertmacro ${DO} "bmp" "Image"
  !insertmacro ${DO} "tif" "Image"
  !insertmacro ${DO} "tiff" "Image"
  !insertmacro ${DO} "avif" "Image"
  !insertmacro ${DO} "svg" "Image"
  !insertmacro ${DO} "mp4" "Video"
  !insertmacro ${DO} "m4v" "Video"
  !insertmacro ${DO} "mkv" "Video"
  !insertmacro ${DO} "webm" "Video"
  !insertmacro ${DO} "mov" "Video"
  !insertmacro ${DO} "avi" "Video"
  !insertmacro ${DO} "wmv" "Video"
  !insertmacro ${DO} "flv" "Video"
  !insertmacro ${DO} "ts" "Video"
  !insertmacro ${DO} "m2ts" "Video"
  !insertmacro ${DO} "mts" "Video"
  !insertmacro ${DO} "mpg" "Video"
  !insertmacro ${DO} "mpeg" "Video"
  !insertmacro ${DO} "3gp" "Video"
  !insertmacro ${DO} "ogv" "Video"
!macroend

!macro AddType EXT KIND
  WriteRegStr HKCU "${CLASSES}\.${EXT}\OpenWithProgids" "UMA.Chrono.${KIND}" ""
  WriteRegStr HKCU "${CLASSES}\Applications\${EXE}\SupportedTypes" ".${EXT}" ""
  WriteRegStr HKCU "${OWN}\Capabilities\FileAssociations" ".${EXT}" "UMA.Chrono.${KIND}"
  WriteRegStr HKCU "${CLASSES}\SystemFileAssociations\.${EXT}\shell\Chrono" "" "Abrir con Chrono"
  WriteRegStr HKCU "${CLASSES}\SystemFileAssociations\.${EXT}\shell\Chrono" "Icon" '"$INSTDIR\${EXE}",0'
  WriteRegStr HKCU "${CLASSES}\SystemFileAssociations\.${EXT}\shell\Chrono\command" "" '"$INSTDIR\${EXE}" "%1"'
!macroend

!macro RemoveType EXT KIND
  DeleteRegValue HKCU "${CLASSES}\.${EXT}\OpenWithProgids" "UMA.Chrono.${KIND}"
  DeleteRegKey /ifempty HKCU "${CLASSES}\.${EXT}\OpenWithProgids"
  ; An old installer of Chrono 1 also made it the type's default here; it would point to nothing.
  ReadRegStr $0 HKCU "${CLASSES}\.${EXT}" ""
  ${If} $0 == "UMA.Chrono.${KIND}"
    DeleteRegValue HKCU "${CLASSES}\.${EXT}" ""
  ${EndIf}
  DeleteRegKey HKCU "${CLASSES}\SystemFileAssociations\.${EXT}\shell\Chrono"
  ; Only the keys left empty; another program's stay.
  DeleteRegKey /ifempty HKCU "${CLASSES}\SystemFileAssociations\.${EXT}\shell"
  DeleteRegKey /ifempty HKCU "${CLASSES}\SystemFileAssociations\.${EXT}"
  DeleteRegKey /ifempty HKCU "${CLASSES}\.${EXT}"
!macroend

!macro AddKind KIND NAME
  WriteRegStr HKCU "${CLASSES}\UMA.Chrono.${KIND}" "" "${NAME}"
  WriteRegStr HKCU "${CLASSES}\UMA.Chrono.${KIND}\DefaultIcon" "" '"$INSTDIR\${EXE}",0'
  WriteRegStr HKCU "${CLASSES}\UMA.Chrono.${KIND}\Application" "ApplicationName" "Chrono"
  WriteRegStr HKCU "${CLASSES}\UMA.Chrono.${KIND}\Application" "ApplicationDescription" "Visor de fotos y videos"
  WriteRegStr HKCU "${CLASSES}\UMA.Chrono.${KIND}\Application" "ApplicationIcon" '"$INSTDIR\${EXE}",0'
  WriteRegStr HKCU "${CLASSES}\UMA.Chrono.${KIND}\shell\open\command" "" '"$INSTDIR\${EXE}" "%1"'
!macroend

; Waits for Chrono to be closed: its file cannot be written while it runs.
!macro WaitClosed UN
Function ${UN}WaitClosed
  again:
  ${IfNot} ${FileExists} "$INSTDIR\${EXE}"
    Return
  ${EndIf}
  ClearErrors
  FileOpen $0 "$INSTDIR\${EXE}" a
  ${IfNot} ${Errors}
    FileClose $0
    Return
  ${EndIf}
  MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "Chrono está abierto. Cerralo y tocá Reintentar." /SD IDCANCEL IDRETRY again
  SetErrorLevel 1
  Abort "Chrono está abierto."
FunctionEnd
!macroend
!insertmacro WaitClosed ""
!insertmacro WaitClosed "un."

Function .onInit
  ${IfNot} ${AtLeastWin10}
    MessageBox MB_ICONSTOP "Chrono necesita Windows 10 o posterior." /SD IDOK
    Abort
  ${EndIf}
FunctionEnd

Section
  !ifdef TEST
    ; Never over the Chrono in use, whatever /D says.
    ${If} $INSTDIR == "$LOCALAPPDATA\Chrono"
      SetErrorLevel 3
      Abort
    ${EndIf}
  !endif
  Call WaitClosed
  SetOutPath "$INSTDIR"
  File "/oname=${EXE}" "..\build\Chrono.exe"
  File "..\build\libmpv-2.dll"
  SetOutPath "$INSTDIR\licencias"
  File "AVISO-DE-TERCEROS.txt"
  File "/oname=opus.txt" "..\third_party\opus\COPYING"
  File "licencias\lgpl-2.1.txt"
  File "licencias\lgpl-3.0.txt"
  File "licencias\gpl-3.0.txt"
  SetOutPath "$INSTDIR"
  ; What only Chrono 1 used.
  Delete "$INSTDIR\ffmpeg.exe"
  Delete "$INSTDIR\chrono-genesis-*.ico"
  WriteUninstaller "$INSTDIR\uninstall.exe"

  !insertmacro AddKind "Image" "Imagen de Chrono"
  !insertmacro AddKind "Video" "Video de Chrono"
  WriteRegStr HKCU "${CLASSES}\Applications\${EXE}" "FriendlyAppName" "Chrono"
  WriteRegStr HKCU "${CLASSES}\Applications\${EXE}\DefaultIcon" "" '"$INSTDIR\${EXE}",0'
  WriteRegStr HKCU "${CLASSES}\Applications\${EXE}\shell\open\command" "" '"$INSTDIR\${EXE}" "%1"'
  WriteRegStr HKCU "${OWN}" "" "$INSTDIR"
  WriteRegStr HKCU "${OWN}\Capabilities" "ApplicationName" "Chrono"
  WriteRegStr HKCU "${OWN}\Capabilities" "ApplicationDescription" "Visor de fotos y videos"
  WriteRegStr HKCU "${OWN}\Capabilities" "ApplicationIcon" '"$INSTDIR\${EXE}",0'
  WriteRegStr HKCU "${ROOT}Software\RegisteredApplications" "Chrono" "Software\UMA Applications\Chrono\Capabilities"
  !insertmacro EachType AddType

  ; Windows' list of programs.
  DeleteRegValue HKCU "${UNINSTALL}" "MainBinaryName"
  WriteRegStr HKCU "${UNINSTALL}" "DisplayName" "Chrono"
  WriteRegStr HKCU "${UNINSTALL}" "DisplayIcon" '"$INSTDIR\${EXE}"'
  WriteRegStr HKCU "${UNINSTALL}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINSTALL}" "Publisher" "UMA Applications"
  WriteRegStr HKCU "${UNINSTALL}" "InstallLocation" '"$INSTDIR"'
  WriteRegStr HKCU "${UNINSTALL}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKCU "${UNINSTALL}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINSTALL}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTALL}" "NoRepair" 1
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  WriteRegDWORD HKCU "${UNINSTALL}" "EstimatedSize" $0
  !ifndef TEST
    CreateShortcut "$SMPROGRAMS\Chrono.lnk" "$INSTDIR\${EXE}"
    System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
  !endif
SectionEnd

Function DesktopShortcut
  CreateShortcut "$DESKTOP\Chrono.lnk" "$INSTDIR\${EXE}"
FunctionEnd

; Uninstalling asks whether what Chrono keeps goes too (it stays unless it is ticked).
Var Forget
Var ForgetBox

Function un.AskPage
  !insertmacro MUI_HEADER_TEXT "Desinstalar Chrono" "Se va a quitar Chrono de esta computadora."
  nsDialogs::Create 1018
  Pop $0
  ${NSD_CreateLabel} 0 0 100% 24u "Tus fotos y videos no se tocan."
  Pop $0
  ${NSD_CreateCheckbox} 0 30u 100% 12u "Borrar también mis favoritos, álbumes, recientes y ajustes"
  Pop $ForgetBox
  GetDlgItem $0 $HWNDPARENT 1
  SendMessage $0 ${WM_SETTEXT} 0 "STR:Desinstalar"
  nsDialogs::Show
FunctionEnd

Function un.AskLeave
  ${NSD_GetState} $ForgetBox $Forget
FunctionEnd

Section "Uninstall"
  Call un.WaitClosed
  Delete "$INSTDIR\${EXE}"
  Delete "$INSTDIR\libmpv-2.dll"
  Delete "$INSTDIR\licencias\AVISO-DE-TERCEROS.txt"
  Delete "$INSTDIR\licencias\opus.txt"
  Delete "$INSTDIR\licencias\lgpl-2.1.txt"
  Delete "$INSTDIR\licencias\lgpl-3.0.txt"
  Delete "$INSTDIR\licencias\gpl-3.0.txt"
  Delete "$INSTDIR\uninstall.exe"
  RMDir "$INSTDIR\licencias"
  RMDir "$INSTDIR"  ; only when nothing else is there

  !insertmacro EachType RemoveType
  DeleteRegKey HKCU "${CLASSES}\UMA.Chrono.Image"
  DeleteRegKey HKCU "${CLASSES}\UMA.Chrono.Video"
  DeleteRegKey HKCU "${CLASSES}\Applications\${EXE}"
  DeleteRegValue HKCU "${ROOT}Software\RegisteredApplications" "Chrono"
  DeleteRegKey HKCU "${OWN}"
  DeleteRegKey HKCU "${UNINSTALL}"
  !ifndef TEST
    Delete "$SMPROGRAMS\Chrono.lnk"
    Delete "$DESKTOP\Chrono.lnk"
    ${If} $Forget == ${BST_CHECKED}
      RMDir /r "$APPDATA\UMA Applications\Chrono 2"
      RMDir /r "$LOCALAPPDATA\UMA Applications\Chrono 2"
      RMDir "$APPDATA\UMA Applications"
      RMDir "$LOCALAPPDATA\UMA Applications"
      DeleteRegKey HKCU "Software\UMA Applications\Chrono 2"
    ${EndIf}
    System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
  !endif
  DeleteRegKey /ifempty HKCU "${ROOT}Software\UMA Applications"
SectionEnd
