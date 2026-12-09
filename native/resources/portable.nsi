Unicode true
Target amd64-unicode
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
    System::Call 'kernel32::GetCurrentDirectoryW(i ${NSIS_MAX_STRLEN}, w .r4) i.r5'
    ${If} $5 == 0
    ${OrIf} $5 >= ${NSIS_MAX_STRLEN}
        StrCpy $4 "$EXEDIR"
    ${EndIf}

    ; Each build has its own directory. Opening the lock file without sharing
    ; lets simultaneous launches wait and recovers automatically after a crash.
    StrCpy $INSTDIR "$LOCALAPPDATA\VideoSorter\Runtime\${PACKAGE_ID}"
    ClearErrors
    CreateDirectory "$INSTDIR"
    IfErrors prepare_failed
    StrCpy $3 600
acquire_lock:
    System::Call 'kernel32::CreateFileW(w "$INSTDIR\runtime.lock", i 0x40000000, i 0, p 0, i 4, i 0x80, p 0) p.r1 ?e'
    Pop $2
    ${If} $1 == -1
        ${If} $2 != 32
        ${OrIf} $3 <= 0
            Goto prepare_failed
        ${EndIf}
        IntOp $3 $3 - 1
        Sleep 100
        Goto acquire_lock
    ${EndIf}

    IfFileExists "$INSTDIR\runtime.ready" 0 unpack
    IfFileExists "$INSTDIR\VideoSorterNative.exe" 0 unpack
    IfFileExists "$INSTDIR\Qt6Core.dll" 0 unpack
    IfFileExists "$INSTDIR\platforms\qwindows.dll" 0 unpack
    IfFileExists "$INSTDIR\sqldrivers\qsqlite.dll" 0 unpack
    IfFileExists "$INSTDIR\multimedia\ffmpegmediaplugin.dll" ready unpack

unpack:
    Delete "$INSTDIR\runtime.ready"
    ClearErrors
    SetOutPath "$INSTDIR"
    IfErrors unpack_failed
    File /r "${PAYLOAD_DIR}/*"
    IfErrors unpack_failed
    FileOpen $5 "$INSTDIR\runtime.ready" w
    IfErrors unpack_failed
    FileWrite $5 "${PACKAGE_ID}$\r$\n"
    FileClose $5
    IfErrors unpack_failed

ready:
    System::Call 'kernel32::CloseHandle(p r1)'
    SetOutPath "$4"
    ClearErrors
    ExecWait '"$INSTDIR\VideoSorterNative.exe" $0' $6
    IfErrors launch_failed
    SetErrorLevel $6
    Goto done

unpack_failed:
    Delete "$INSTDIR\runtime.ready"
    System::Call 'kernel32::CloseHandle(p r1)'
prepare_failed:
    MessageBox MB_OK|MB_ICONSTOP "VideoSorter could not prepare its runtime files." /SD IDOK
    SetErrorLevel 1
    Goto done

launch_failed:
    MessageBox MB_OK|MB_ICONSTOP "VideoSorter could not start." /SD IDOK
    SetErrorLevel 1
done:
SectionEnd
