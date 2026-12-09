Unicode true
!include "FileFunc.nsh"
!include "LogicLib.nsh"

Name "VideoSorter"
OutFile "${OUTPUT_FILE}"
Icon "${ICON_FILE}"
VIProductVersion "${APP_VERSION}.0"
VIAddVersionKey "ProductName" "VideoSorter"
VIAddVersionKey "FileDescription" "VideoSorter"
VIAddVersionKey "FileVersion" "${APP_VERSION}"
VIAddVersionKey "ProductVersion" "${APP_VERSION}"
VIAddVersionKey "OriginalFilename" "VideoSorter.exe"
VIAddVersionKey "LegalCopyright" "VideoSorter contributors"
RequestExecutionLevel user
SilentInstall silent
SetCompressor /SOLID lzma

Section
    ${GetParameters} $0
    System::Call 'kernel32::GetCurrentDirectoryW(i ${NSIS_MAX_STRLEN}, w .r1) i.r2'
    ${If} $2 == 0
    ${OrIf} $2 >= ${NSIS_MAX_STRLEN}
        StrCpy $1 "$EXEDIR"
    ${EndIf}

    ; NSIS gives each process a temporary directory and removes it on exit.
    ; Wait for the player to close before NSIS cleans up its loaded DLLs.
    ClearErrors
    InitPluginsDir
    IfErrors prepare_failed
    SetOutPath "$PLUGINSDIR\VideoSorter"
    IfErrors prepare_failed
    !cd "${PAYLOAD_DIR}"
    File /r "*"
    IfErrors prepare_failed

    SetOutPath "$1"
    ClearErrors
    ExecWait '"$PLUGINSDIR\VideoSorter\VideoSorterNative.exe" $0' $2
    IfErrors launch_failed
    SetErrorLevel $2
    Goto done

prepare_failed:
    MessageBox MB_OK|MB_ICONSTOP "VideoSorter could not prepare its temporary runtime files." /SD IDOK
    SetErrorLevel 1
    Goto done

launch_failed:
    MessageBox MB_OK|MB_ICONSTOP "VideoSorter could not start." /SD IDOK
    SetErrorLevel 1
done:
SectionEnd
