; Chrono 2's installer: per user, no administrator. It takes Chrono 1's place: the same folder, the same
; name for the program (chrono-viewer.exe), the same entry in Windows' list of programs and the same file
; types, so whatever Windows already opens with Chrono goes on opening with it. Chrono 1's own data stays.
; Built by tools/bundle.sh. With /DTEST=<name> every key goes under HKCU\Software\<name> and nothing is put
; in the Start menu or told to Windows, to try it without touching the installed Chrono.
Unicode true
ManifestDPIAware true
SetCompressor /SOLID lzma
RequestExecutionLevel user

!define VERSION "2.1.0"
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
VIAddVersionKey /LANG=0 "FileDescription" "Chrono installer"
VIAddVersionKey /LANG=0 "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=0 "ProductVersion" "${VERSION}"
VIAddVersionKey /LANG=0 "LegalCopyright" "UMA Applications"

!define MUI_ICON "..\res\chrono.ico"
!define MUI_UNICON "..\res\chrono.ico"
!define MUI_HEADERIMAGE
!define MUI_HEADERIMAGE_BITMAP "header.bmp"
!define MUI_WELCOMEFINISHPAGE_BITMAP "sidebar.bmp"
!define MUI_ABORTWARNING
!define MUI_ABORTWARNING_TEXT "Quit without installing Chrono?"

!define MUI_WELCOMEPAGE_TITLE "Chrono ${VERSION}"
!define MUI_WELCOMEPAGE_TEXT "This will install Chrono, the photo and video viewer.$\r$\n$\r$\nIf you have an earlier version, this one replaces it."
!insertmacro MUI_PAGE_WELCOME
!define MUI_PAGE_HEADER_TEXT "Folder"
!define MUI_PAGE_HEADER_SUBTEXT "Choose where to install Chrono."
!define MUI_DIRECTORYPAGE_TEXT_TOP "Chrono will be installed in this folder. To use another one, pick it with Browse."
!insertmacro MUI_PAGE_DIRECTORY
!define MUI_PAGE_HEADER_TEXT "Installing"
!define MUI_PAGE_HEADER_SUBTEXT "Chrono is being installed."
!define MUI_INSTFILESPAGE_FINISHHEADER_TEXT "Done"
!define MUI_INSTFILESPAGE_FINISHHEADER_SUBTEXT "Chrono is installed."
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_TITLE "Chrono is installed"
!define MUI_FINISHPAGE_TEXT "You can now open your photos and videos with Chrono."
!define MUI_FINISHPAGE_RUN "$INSTDIR\${EXE}"
!define MUI_FINISHPAGE_RUN_TEXT "Open Chrono"
!define MUI_FINISHPAGE_SHOWREADME ""
!define MUI_FINISHPAGE_SHOWREADME_TEXT "Create a desktop shortcut"
!define MUI_FINISHPAGE_SHOWREADME_FUNCTION DesktopShortcut
!define MUI_FINISHPAGE_SHOWREADME_NOTCHECKED
!insertmacro MUI_PAGE_FINISH

UninstPage custom un.AskPage un.AskLeave
!define MUI_PAGE_HEADER_TEXT "Uninstalling"
!define MUI_PAGE_HEADER_SUBTEXT "Chrono is being removed from this computer."
!define MUI_UNINSTFILESPAGE_FINISHHEADER_TEXT "Done"
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

; What Chrono opens. The same lists are in src/image.cpp. (Once Chrono runs in Spanish it writes the names
; below in Spanish: nameInWindows, src/actions.cpp.)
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
  WriteRegStr HKCU "${CLASSES}\SystemFileAssociations\.${EXT}\shell\Chrono" "" "Open with Chrono"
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
  WriteRegStr HKCU "${CLASSES}\UMA.Chrono.${KIND}\Application" "ApplicationDescription" "Photo and video viewer"
  WriteRegStr HKCU "${CLASSES}\UMA.Chrono.${KIND}\Application" "ApplicationIcon" '"$INSTDIR\${EXE}",0'
  WriteRegStr HKCU "${CLASSES}\UMA.Chrono.${KIND}\shell\open\command" "" '"$INSTDIR\${EXE}" "%1"'
!macroend

; Waits for the Chrono in the folder $1 to be closed: its file cannot be written while it runs.
!macro WaitClosed UN
Function ${UN}WaitClosed
  again:
  ${IfNot} ${FileExists} "$1\${EXE}"
    Return
  ${EndIf}
  ClearErrors
  FileOpen $0 "$1\${EXE}" a
  ${IfNot} ${Errors}
    FileClose $0
    Return
  ${EndIf}
  MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "Chrono is open. Close it and press Retry." /SD IDCANCEL IDRETRY again
  SetErrorLevel 1
  Abort "Chrono is open."
FunctionEnd
!macroend
!insertmacro WaitClosed ""
!insertmacro WaitClosed "un."

; Chrono's own files in a folder, and the folder when nothing else is there.
!macro RemoveFiles FOLDER
  Delete "${FOLDER}\${EXE}"
  Delete "${FOLDER}\libmpv-2.dll"
  Delete "${FOLDER}\licencias\AVISO-DE-TERCEROS.txt"
  Delete "${FOLDER}\licencias\opus.txt"
  Delete "${FOLDER}\licencias\lgpl-2.1.txt"
  Delete "${FOLDER}\licencias\lgpl-3.0.txt"
  Delete "${FOLDER}\licencias\gpl-3.0.txt"
  Delete "${FOLDER}\uninstall.exe"
  RMDir "${FOLDER}\licencias"
  RMDir "${FOLDER}"
!macroend

; What only Chrono 1 used.
!macro RemoveChrono1Files FOLDER
  Delete "${FOLDER}\ffmpeg.exe"
  Delete "${FOLDER}\chrono-genesis-*.ico"
!macroend

Function .onInit
  ${IfNot} ${AtLeastWin10}
    MessageBox MB_ICONSTOP "Chrono needs Windows 10 or later." /SD IDOK
    Abort
  ${EndIf}
FunctionEnd

Var Earlier  ; the folder of the Chrono that is installed, when it is another one

Section
  !ifdef TEST
    ; Never over the Chrono in use, whatever /D says.
    ${If} $INSTDIR == "$LOCALAPPDATA\Chrono"
      SetErrorLevel 3
      Abort
    ${EndIf}
  !endif
  StrCpy $1 $INSTDIR
  Call WaitClosed
  SetOutPath "$INSTDIR"
  ReadRegStr $Earlier HKCU "${OWN}" ""
  ${If} $Earlier != ""
    ; The same folder may go by two names: a file put in this one shows in the other then.
    FileOpen $0 "$INSTDIR\chrono-setup.tmp" w
    FileClose $0
    ${If} ${FileExists} "$Earlier\chrono-setup.tmp"
    ${OrIfNot} ${FileExists} "$Earlier\${EXE}"
      StrCpy $Earlier ""
    ${EndIf}
    Delete "$INSTDIR\chrono-setup.tmp"
  ${EndIf}
  ${If} $Earlier != ""
    StrCpy $1 $Earlier
    Call WaitClosed
  ${EndIf}
  ${If} ${FileExists} "$INSTDIR\${EXE}"
    !insertmacro RemoveChrono1Files "$INSTDIR"
  ${Else}
    ; With no Chrono in the folder, a file of the same name is someone else's.
    Rename "$INSTDIR\libmpv-2.dll" "$INSTDIR\libmpv-2.dll.old"
  ${EndIf}
  File "/oname=${EXE}" "..\build\Chrono.exe"
  File "..\build\libmpv-2.dll"
  SetOutPath "$INSTDIR\licencias"
  File "AVISO-DE-TERCEROS.txt"
  File "/oname=opus.txt" "..\third_party\opus\COPYING"
  File "licencias\lgpl-2.1.txt"
  File "licencias\lgpl-3.0.txt"
  File "licencias\gpl-3.0.txt"
  SetOutPath "$INSTDIR"
  WriteUninstaller "$INSTDIR\uninstall.exe"

  !insertmacro AddKind "Image" "Chrono image"
  !insertmacro AddKind "Video" "Chrono video"
  WriteRegStr HKCU "${CLASSES}\Applications\${EXE}" "FriendlyAppName" "Chrono"
  WriteRegStr HKCU "${CLASSES}\Applications\${EXE}\DefaultIcon" "" '"$INSTDIR\${EXE}",0'
  WriteRegStr HKCU "${CLASSES}\Applications\${EXE}\shell\open\command" "" '"$INSTDIR\${EXE}" "%1"'
  WriteRegStr HKCU "${OWN}" "" "$INSTDIR"
  WriteRegStr HKCU "${OWN}\Capabilities" "ApplicationName" "Chrono"
  WriteRegStr HKCU "${OWN}\Capabilities" "ApplicationDescription" "Photo and video viewer"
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
  ; The copy in the other folder goes once this one is in place, and nothing points to it.
  ${If} $Earlier != ""
    !insertmacro RemoveChrono1Files "$Earlier"
    !insertmacro RemoveFiles "$Earlier"
    !ifndef TEST
      ${If} ${FileExists} "$DESKTOP\Chrono.lnk"
        CreateShortcut "$DESKTOP\Chrono.lnk" "$INSTDIR\${EXE}"
      ${EndIf}
    !endif
  ${EndIf}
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
  !insertmacro MUI_HEADER_TEXT "Uninstall Chrono" "Chrono will be removed from this computer."
  nsDialogs::Create 1018
  Pop $0
  ${NSD_CreateLabel} 0 0 100% 24u "Your photos and videos are not touched."
  Pop $0
  ${NSD_CreateCheckbox} 0 30u 100% 12u "Also delete my favorites, albums, recents and settings"
  Pop $ForgetBox
  GetDlgItem $0 $HWNDPARENT 1
  SendMessage $0 ${WM_SETTEXT} 0 "STR:Uninstall"
  nsDialogs::Show
FunctionEnd

Function un.AskLeave
  ${NSD_GetState} $ForgetBox $Forget
FunctionEnd

Section "Uninstall"
  StrCpy $1 $INSTDIR
  Call un.WaitClosed
  !insertmacro RemoveFiles "$INSTDIR"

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
    ${Else}
      ; The thumbnails go all the same (up to 1 GB, and they can be made again), but not the wallpaper
      ; Chrono made, which Windows may be showing.
      StrCpy $3 "$LOCALAPPDATA\UMA Applications\Chrono 2"
      FindFirst $0 $1 "$3\cache\*.*"
      ${DoUntil} $1 == ""
        StrCpy $2 $1 17
        ${If} $2 != "fondo-de-pantalla"
          Delete "$3\cache\$1"
        ${EndIf}
        FindNext $0 $1
      ${Loop}
      FindClose $0
      RMDir "$3\cache"
      RMDir "$3"
      RMDir "$LOCALAPPDATA\UMA Applications"
    ${EndIf}
    System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
  !endif
  DeleteRegKey /ifempty HKCU "${ROOT}Software\UMA Applications"
SectionEnd
