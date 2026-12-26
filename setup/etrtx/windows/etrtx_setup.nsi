; etrtx_setup.nsi: the ETL-RTX downloader setup for Windows 10/11 x64 (made by setup/etrtx/make_windows_setup.sh).
;
; The setup holds the programs only (q2rtx.exe, etlengine.dll, shaders, launchers, licences). Every data file is
; fetched on the player's PC from the source named in etrtx_manifest.json and checked against its sha256:
;   - ET's pak0-2.pk3: copied from a Wolfenstein: ET or ET: Legacy install (registry), else ET: Legacy's mirror
;   - NVIDIA's q2rtx_media.pkz + blue_noise.pkz: from NVIDIA's own Quake II RTX 1.7.0 release archive on GitHub
;   - ET: Legacy 2.86.2's own mod (pk3, qagame_mp_x64.dll) and Omni-Bot: from etlegacy.com's Windows package
;   - this project's packs and the 19 maps: from the project's server
; A file that is already there and correct is skipped, so running setup again repairs or completes an install.
; Downloads use Windows' own curl.exe (resume, retry; Windows 10 1803 or newer), else urlmon; archives are unpacked with
; Windows' own tar.exe. Hashes use Windows' CryptoAPI. No third-party NSIS plugin.
;
; Command line: /S silent; /D=<folder> install folder (last, unquoted); /LOCAL=<folder> use data files, archives or an
; omni-bot folder you downloaded yourself (by hand, INSTALL.md), checked by sha256; /ETDIR=<folder> your ET install;
; /KEEP keep the downloaded archives in <install>\downloads; /NODATA programs only.
;
; makensis -DVERSION=<v> -DSTAGE=<staged programs> -DFILESNSH=<generated steps> -DOUTEXE=<setup.exe> etrtx_setup.nsi
Unicode true
SetCompressor /SOLID lzma
SetCompressorDictSize 64
RequestExecutionLevel user
ManifestDPIAware true

!include "MUI2.nsh"
!include "x64.nsh"
!include "LogicLib.nsh"
!include "FileFunc.nsh"
!include "WordFunc.nsh"

!ifndef VERSION
  !error "-DVERSION= missing"
!endif
Name "ETL-RTX ${VERSION}"
OutFile "${OUTEXE}"
InstallDir "C:\Games\ETL-RTX"
InstallDirRegKey HKCU "Software\ETL-RTX" "InstallDir"
BrandingText "ETL-RTX ${VERSION}"
VIProductVersion "1.0.0.0"
VIAddVersionKey "ProductName" "ETL-RTX"
VIAddVersionKey "FileDescription" "ETL-RTX ${VERSION} setup (downloads the game data)"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "GPL v2 / GPL v3 parts; see licences"

!include "${FILESNSH}"

!define MUI_ABORTWARNING
!define MUI_WELCOMEPAGE_TITLE "ETL-RTX ${VERSION}"
!define MUI_WELCOMEPAGE_TEXT "Wolfenstein: Enemy Territory (ET: Legacy 2.86.2) drawn by the Quake II RTX path tracer. Needs an NVIDIA RTX graphics card.$\r$\n$\r$\nThis setup holds the programs only. It downloads the game data (about 3.4 GB; NVIDIA's 1 GB archive is unpacked and then deleted) from its official sources and checks every file:$\r$\n - ET's pak0-2.pk3: copied from your ET / ET: Legacy install, else ET: Legacy's mirror$\r$\n - NVIDIA's Quake II RTX 1.7.0 media: from NVIDIA's GitHub release$\r$\n - ET: Legacy 2.86.2 mod and Omni-Bot: from etlegacy.com$\r$\n - texture packs and 19 maps: from the project's server$\r$\n$\r$\nRun setup again at any time: it only fetches what is missing. Install into a folder you can write (not Program Files)."
!define MUI_FINISHPAGE_SHOWREADME "$INSTDIR\README.txt"
!define MUI_FINISHPAGE_RUN "$INSTDIR\play.bat"
!define MUI_FINISHPAGE_RUN_TEXT "Play now (etl_adlernest, 6 bots)"
!define MUI_FINISHPAGE_RUN_NOTCHECKED

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${STAGE}\licences\README.txt"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Var Missing      ; what could not be fetched (shown at the end)
Var Cancelled    ; the player chose Cancel once: no more questions
Var LocalDir     ; /LOCAL=
Var EtDir        ; /ETDIR=
Var EtVanilla
Var EtLegacy
Var Keep
Var NoData
Var Curl
Var Tar
Var ArcNeed
Var ArcFile
Var ArcX
; parameters of the steps below
Var pPath
Var pSize
Var pSha
Var pEt
Var pUrl1
Var pUrl2
Var pMember
Var pCheck
Var pResume
Var pName

; ---- helpers -------------------------------------------------------------------------------------------------

; $R0 = file -> $R1 = sha256 in lower-case hex, or "" when it cannot be read (Windows CryptoAPI, PROV_RSA_AES)
Function HashFile
  Push $0
  Push $1
  Push $2
  Push $3
  Push $4
  Push $5
  Push $6
  Push $7
  Push $8
  Push $9
  StrCpy $R1 ""
  StrCpy $6 ""
  System::Call 'advapi32::CryptAcquireContextW(*p .r1, p 0, p 0, i 24, i 0xF0000000) i .r0'
  IntCmp $0 0 h_end
  System::Call 'advapi32::CryptCreateHash(p r1, i 0x800C, p 0, i 0, *p .r2) i .r0'
  IntCmp $0 0 h_ctx
  System::Call 'kernel32::CreateFileW(w R0, i 0x80000000, i 1, p 0, i 3, i 0x08000080, p 0) p .r3'
  IntCmp $3 -1 h_hash
  IntCmp $3 0 h_hash
  System::Alloc 4194304
  Pop $4
  h_read:
    System::Call 'kernel32::ReadFile(p r3, p r4, i 4194304, *i .r5, p 0) i .r0'
    IntCmp $0 0 h_fail
    IntCmp $5 0 h_done
    System::Call 'advapi32::CryptHashData(p r2, p r4, i r5, i 0) i .r0'
    IntCmp $0 0 h_fail
    Goto h_read
  h_fail:
    StrCpy $6 "fail"
  h_done:
  System::Call 'kernel32::CloseHandle(p r3)'
  StrCmp $6 "fail" h_free
  System::Call 'advapi32::CryptGetHashParam(p r2, i 2, p r4, *i 32, i 0) i .r0'
  IntCmp $0 0 h_free
  StrCpy $7 0
  h_hex:
    IntOp $8 $4 + $7
    System::Call "*$8(&i1 .r9)"
    IntOp $9 $9 & 0xFF
    IntFmt $9 "%02x" $9
    StrCpy $R1 "$R1$9"
    IntOp $7 $7 + 1
    IntCmp $7 32 0 h_hex
  h_free:
  System::Free $4
  h_hash:
  System::Call 'advapi32::CryptDestroyHash(p r2)'
  h_ctx:
  System::Call 'advapi32::CryptReleaseContext(p r1, i 0)'
  h_end:
  Pop $9
  Pop $8
  Pop $7
  Pop $6
  Pop $5
  Pop $4
  Pop $3
  Pop $2
  Pop $1
  Pop $0
FunctionEnd

; $R0 = file -> $R1 = its size in bytes as text ("-1" when missing; files here are below 2 GB)
Function SizeOf
  Push $0
  Push $1
  Push $2
  StrCpy $R1 "-1"
  System::Call '*(i, l, l, l, i, i) p .r0'
  System::Call 'kernel32::GetFileAttributesExW(w R0, i 0, p r0) i .r1'
  ${If} $1 != 0
    System::Call '*$0(i, l, l, l, i .r1, i .r2)'
    ${If} $1 == 0
      IntFmt $R1 "%u" $2
    ${Else}
      StrCpy $R1 "2147483648"
    ${EndIf}
  ${EndIf}
  System::Free $0
  Pop $2
  Pop $1
  Pop $0
FunctionEnd

; $R0 = file, $R2 = size, $R3 = sha256 -> $R1 = "ok" or ""
Function IsGood
  Push $R0
  Call SizeOf
  Pop $R0
  ${If} $R1 == $R2
    Call HashFile
    ${If} $R1 == $R3
      StrCpy $R1 "ok"
      Return
    ${EndIf}
  ${EndIf}
  StrCpy $R1 ""
FunctionEnd

; run $R0 (a command line) without a window; while it runs, show how big $R2 has grown (of $R4 bytes)
; -> $R5 = exit code ("" when it could not start)
Function RunWatch
  Push $0
  Push $1
  Push $2
  Push $3
  Push $4
  Push $5
  Push $6
  Push $7
  StrCpy $R5 ""
  System::Call '*(i 68, i, i, i, i, i, i, i, i, i, i, i, i, i, i, i, i) p .r1'
  System::Call '*(p, p, i, i) p .r2'
  System::Call 'kernel32::CreateProcessW(p 0, w R0, p 0, p 0, i 0, i 0x08000000, p 0, p 0, p r1, p r2) i .r0'
  ${If} $0 != 0
    System::Call '*$2(p .r3, p .r4)'
    IntOp $6 $R4 / 1048576
    ${Do}
      System::Call 'kernel32::WaitForSingleObject(p r3, i 1000) i .r0'
      ${If} $0 <> 258
        ${Break}
      ${EndIf}
      Push $R0
      Push $R1
      StrCpy $R0 $R2
      Call SizeOf
      StrCpy $7 $R1
      Pop $R1
      Pop $R0
      ${If} $7 != "-1"
        IntOp $7 $7 / 1048576
        SetDetailsPrint textonly
        DetailPrint "$pName: $7 of $6 MB"
        SetDetailsPrint both
      ${EndIf}
    ${Loop}
    System::Call 'kernel32::GetExitCodeProcess(p r3, *i .r5)'
    StrCpy $R5 $5
    System::Call 'kernel32::CloseHandle(p r3)'
    System::Call 'kernel32::CloseHandle(p r4)'
  ${EndIf}
  System::Free $1
  System::Free $2
  Pop $7
  Pop $6
  Pop $5
  Pop $4
  Pop $3
  Pop $2
  Pop $1
  Pop $0
FunctionEnd

; $R0 = URL, $R2 = .part file, $R4 = expected size, $pResume = 1 when the server allows ranges
; -> the .part exists afterwards when something came (the caller checks it)
Function Fetch
  Push $0
  Push $1
  Push $R0
  StrCpy $1 $R0
  ${If} $pResume != "1"
    Delete "$R2"
  ${EndIf}
  ${If} $Curl != ""
    StrCpy $0 1
    ${Do}
      ${If} $pResume == "1"
        StrCpy $R0 '"$Curl" -fL --retry 5 --retry-delay 5 --connect-timeout 20 -A etrtx-installer -sS -C - -o "$R2" "$1"'
      ${Else}
        StrCpy $R0 '"$Curl" -fL --retry 5 --retry-delay 5 --connect-timeout 20 -A etrtx-installer -sS -o "$R2" "$1"'
      ${EndIf}
      Call RunWatch
      ${If} $R5 == "0"
        ${Break}
      ${EndIf}
      DetailPrint "  curl.exe exit code $R5 (try $0 of 3)"
      ${If} $R5 == "33"
        StrCpy $pResume "0"     ; the server does not resume after all: start again
      ${EndIf}
      ${If} $pResume != "1"
        Delete "$R2"
      ${EndIf}
      IntOp $0 $0 + 1
      ${If} $0 > 3
        ${Break}
      ${EndIf}
      Sleep 3000
    ${Loop}
  ${Else}
    DetailPrint "  (no curl.exe on this Windows: downloading without resume)"
    Delete "$R2"
    System::Call 'wininet::DeleteUrlCacheEntryW(w r1) i .r0'
    System::Call 'urlmon::URLDownloadToFileW(p 0, w r1, w R2, i 0, p 0) i .r0'
    ${If} $0 != 0
      DetailPrint "  download failed (code $0)"
      Delete "$R2"
    ${EndIf}
  ${EndIf}
  Pop $R0
  Pop $1
  Pop $0
FunctionEnd

; $R0 = source file -> copy to $INSTDIR\$pPath if its size and sha256 are right; $R1 = "ok" or ""
Function TakeFrom
  StrCpy $R1 ""
  ${IfNot} ${FileExists} "$R0"
    Return
  ${EndIf}
  ${If} "$R0" == "$INSTDIR\$pPath"
    Return
  ${EndIf}
  StrCpy $R2 $pSize
  StrCpy $R3 $pSha
  Call IsGood
  ${If} $R1 != "ok"
    DetailPrint "  $R0 is not the right file (size or sha256 differ), not used"
    StrCpy $R1 ""
    Return
  ${EndIf}
  ${GetParent} "$INSTDIR\$pPath" $R5
  CreateDirectory "$R5"
  Delete "$INSTDIR\$pPath.part"
  CopyFiles /SILENT /FILESONLY "$R0" "$INSTDIR\$pPath.part"
  Push $R0
  StrCpy $R0 "$INSTDIR\$pPath.part"
  Call IsGood
  Pop $R0
  ${If} $R1 == "ok"
    Delete "$INSTDIR\$pPath"
    Rename "$INSTDIR\$pPath.part" "$INSTDIR\$pPath"
    DetailPrint "$pPath: copied from $R0"
  ${Else}
    Delete "$INSTDIR\$pPath.part"
    StrCpy $R1 ""
  ${EndIf}
FunctionEnd

; ask Retry / Cancel ($0 = the message); -> $R1 = "retry" or ""
Function AskRetry
  StrCpy $R1 ""
  ${If} $Cancelled != ""
    Return
  ${EndIf}
  MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "$0$\r$\n$\r$\nRetry, or Cancel: go on without it (run setup again later; it only fetches what is missing)." /SD IDCANCEL IDRETRY retry
  StrCpy $Cancelled 1
  Return
  retry:
  StrCpy $R1 "retry"
FunctionEnd

; one plain file: $pPath $pSize $pSha $pEt $pUrl1 $pUrl2
Function DoFile
  ${GetFileName} "$pPath" $pName
  StrCpy $R0 "$INSTDIR\$pPath"
  StrCpy $R2 $pSize
  StrCpy $R3 $pSha
  Call IsGood
  ${If} $R1 == "ok"
    DetailPrint "$pPath: there and correct"
    Return
  ${EndIf}
  ${If} $LocalDir != ""
    StrCpy $R0 "$LocalDir\$pName"
    Call TakeFrom
    ${If} $R1 == "ok"
      Return
    ${EndIf}
  ${EndIf}
  ${If} $pEt == "1"
    ${ForEach} $9 1 5 + 1
      StrCpy $R0 ""
      ${If} $9 == 1
      ${AndIf} $EtDir != ""
        StrCpy $R0 "$EtDir\etmain\$pName"
      ${ElseIf} $9 == 2
      ${AndIf} $EtVanilla != ""
        StrCpy $R0 "$EtVanilla\etmain\$pName"
      ${ElseIf} $9 == 3
      ${AndIf} $EtLegacy != ""
        StrCpy $R0 "$EtLegacy\etmain\$pName"
      ${ElseIf} $9 == 4
        StrCpy $R0 "$EXEDIR\etmain\$pName"
      ${ElseIf} $9 == 5
        StrCpy $R0 "$EXEDIR\$pName"
      ${EndIf}
      ${If} $R0 != ""
        Call TakeFrom
        ${If} $R1 == "ok"
          Return
        ${EndIf}
      ${EndIf}
    ${Next}
  ${EndIf}
  ${GetParent} "$INSTDIR\$pPath" $R5
  CreateDirectory "$R5"
  ${Do}
    ${ForEach} $9 1 2 + 1
      ${If} $9 == 1
        StrCpy $R0 $pUrl1
      ${Else}
        StrCpy $R0 $pUrl2
      ${EndIf}
      ${If} $R0 != ""
        IntOp $8 $pSize / 1048576
        DetailPrint "$pPath: downloading $8 MB from $R0"
        StrCpy $R2 "$INSTDIR\$pPath.part"
        StrCpy $R4 $pSize
        StrCpy $pResume "1"
        Call Fetch
        Push $R0
        StrCpy $R0 "$INSTDIR\$pPath.part"
        StrCpy $R2 $pSize
        StrCpy $R3 $pSha
        Call IsGood
        Pop $R0
        ${If} $R1 == "ok"
          Delete "$INSTDIR\$pPath"
          Rename "$INSTDIR\$pPath.part" "$INSTDIR\$pPath"
          DetailPrint "$pPath: downloaded, sha256 OK"
          Return
        ${EndIf}
        DetailPrint "$pPath: the download is incomplete or damaged (size/sha256)"
        Delete "$INSTDIR\$pPath.part"
      ${EndIf}
    ${Next}
    StrCpy $0 "Could not download $pPath from$\r$\n$pUrl1"
    Call AskRetry
  ${LoopUntil} $R1 != "retry"
  StrCpy $Missing "$Missing$\r$\n  $pPath"
FunctionEnd

; member of an archive: missing or wrong? (also takes it from /LOCAL) -> $ArcNeed = 1 when the archive is needed
Function NeedMember
  ${GetFileName} "$pPath" $pName
  StrCpy $R0 "$INSTDIR\$pPath"
  StrCpy $R2 $pSize
  StrCpy $R3 $pSha
  Call IsGood
  ${If} $R1 == "ok"
    DetailPrint "$pPath: there and correct"
    Return
  ${EndIf}
  ${If} $LocalDir != ""
    StrCpy $R0 "$LocalDir\$pName"
    Call TakeFrom
    ${If} $R1 == "ok"
      Return
    ${EndIf}
  ${EndIf}
  StrCpy $ArcNeed 1
FunctionEnd

; a folder from an archive ($pPath, its check file $pCheck with sha256 $pSha)
Function NeedTree
  ${GetFileName} "$pPath" $pName
  StrCpy $R0 "$INSTDIR\$pPath\$pCheck"
  Call HashFile
  ${If} $R1 == $pSha
    DetailPrint "$pPath\: there and correct"
    Return
  ${EndIf}
  ${If} $LocalDir != ""
    StrCpy $R0 "$LocalDir\$pName\$pCheck"
    Call HashFile
    ${If} $R1 == $pSha
      CreateDirectory "$INSTDIR\$pPath"
      CopyFiles /SILENT "$LocalDir\$pName\*.*" "$INSTDIR\$pPath"
      DetailPrint "$pPath\: copied from $LocalDir\$pName"
      Return
    ${EndIf}
  ${EndIf}
  StrCpy $ArcNeed 1
FunctionEnd

; the archive $pName ($pSize, $pSha, $pResume, $pUrl1) -> $ArcFile = the checked archive, or ""
Function GetArchive
  StrCpy $ArcFile ""
  ${If} $Tar == ""
    DetailPrint "$pName: Windows' tar.exe is missing (Windows 10 1803 or newer has it): cannot unpack"
    Return
  ${EndIf}
  CreateDirectory "$INSTDIR\downloads"
  StrCpy $R2 $pSize
  StrCpy $R3 $pSha
  ${If} $LocalDir != ""
    StrCpy $R0 "$LocalDir\$pName"
    Call IsGood
    ${If} $R1 == "ok"
      StrCpy $ArcFile $R0
      DetailPrint "$pName: using $R0"
      Return
    ${EndIf}
  ${EndIf}
  StrCpy $R0 "$INSTDIR\downloads\$pName"
  Call IsGood
  ${If} $R1 == "ok"
    StrCpy $ArcFile $R0
    Return
  ${EndIf}
  ${Do}
    IntOp $8 $pSize / 1048576
    DetailPrint "$pName: downloading $8 MB from $pUrl1"
    StrCpy $R0 $pUrl1
    StrCpy $R2 "$INSTDIR\downloads\$pName.part"
    StrCpy $R4 $pSize
    Push $pResume
    Call Fetch
    Pop $pResume
    StrCpy $R0 "$INSTDIR\downloads\$pName.part"
    StrCpy $R2 $pSize
    StrCpy $R3 $pSha
    Call IsGood
    ${If} $R1 == "ok"
      Delete "$INSTDIR\downloads\$pName"
      Rename "$INSTDIR\downloads\$pName.part" "$INSTDIR\downloads\$pName"
      StrCpy $ArcFile "$INSTDIR\downloads\$pName"
      DetailPrint "$pName: downloaded, sha256 OK"
      Return
    ${EndIf}
    DetailPrint "$pName: the download is incomplete or damaged (size/sha256)"
    ${If} $pResume != "1"
      Delete "$INSTDIR\downloads\$pName.part"
    ${EndIf}
    StrCpy $0 "Could not download $pName from$\r$\n$pUrl1"
    Call AskRetry
  ${LoopUntil} $R1 != "retry"
FunctionEnd

; tar.exe -xf $ArcFile -C $ArcX $pMember
Function Untar
  CreateDirectory "$ArcX"
  StrCpy $R0 '"$Tar" -xf "$ArcFile" -C "$ArcX" "$pMember"'
  StrCpy $R2 ""
  StrCpy $R4 0
  StrCpy $pName "unpacking $pMember"
  Call RunWatch
  ${If} $R5 != "0"
    DetailPrint "  tar.exe exit code $R5"
  ${EndIf}
FunctionEnd

Function DoMember
  StrCpy $R0 "$INSTDIR\$pPath"
  Call SizeOf
  ${If} $R1 == $pSize
    StrCpy $R2 $pSize
    StrCpy $R3 $pSha
    Call IsGood
    ${If} $R1 == "ok"
      Return
    ${EndIf}
  ${EndIf}
  Call Untar
  StrCpy $R6 $pMember
  ${WordReplace} $R6 "/" "\" "+" $R6
  StrCpy $R0 "$ArcX\$R6"
  StrCpy $R2 $pSize
  StrCpy $R3 $pSha
  Call IsGood
  ${If} $R1 == "ok"
    ${GetParent} "$INSTDIR\$pPath" $R5
    CreateDirectory "$R5"
    Delete "$INSTDIR\$pPath"
    Rename "$R0" "$INSTDIR\$pPath"
    DetailPrint "$pPath: unpacked, sha256 OK"
  ${Else}
    DetailPrint "$pPath: not in the archive, or its sha256 differs"
    StrCpy $Missing "$Missing$\r$\n  $pPath"
  ${EndIf}
FunctionEnd

Function DoTree
  StrCpy $R0 "$INSTDIR\$pPath\$pCheck"
  Call HashFile
  ${If} $R1 == $pSha
    Return
  ${EndIf}
  Call Untar
  StrCpy $R6 $pMember
  ${WordReplace} $R6 "/" "\" "+" $R6
  StrCpy $R0 "$ArcX\$R6\$pCheck"
  Call HashFile
  ${If} $R1 == $pSha
    CreateDirectory "$INSTDIR\$pPath"
    CopyFiles /SILENT "$ArcX\$R6\*.*" "$INSTDIR\$pPath"
    DetailPrint "$pPath\: unpacked"
  ${Else}
    DetailPrint "$pPath\: not in the archive as expected"
    StrCpy $Missing "$Missing$\r$\n  $pPath\"
  ${EndIf}
FunctionEnd

; ---- the steps the generated list uses -------------------------------------------------------------------------
!macro EtrtxFile PATH SIZE SHA ETI URL1 URL2
  StrCpy $pPath "${PATH}"
  StrCpy $pSize "${SIZE}"
  StrCpy $pSha "${SHA}"
  StrCpy $pEt "${ETI}"
  StrCpy $pUrl1 "${URL1}"
  StrCpy $pUrl2 "${URL2}"
  Call DoFile
!macroend
!macro EtrtxNeedMember PATH SIZE SHA
  StrCpy $pPath "${PATH}"
  StrCpy $pSize "${SIZE}"
  StrCpy $pSha "${SHA}"
  Call NeedMember
!macroend
!macro EtrtxNeedTree PATH CHECK SHA N
  StrCpy $pPath "${PATH}"
  StrCpy $pCheck "${CHECK}"
  StrCpy $pSha "${SHA}"
  Call NeedTree
!macroend
!macro EtrtxArchive FILE SIZE SHA RESUME URL
  StrCpy $pName "${FILE}"
  StrCpy $pSize "${SIZE}"
  StrCpy $pSha "${SHA}"
  StrCpy $pResume "${RESUME}"
  StrCpy $pUrl1 "${URL}"
  Call GetArchive
  StrCpy $ArcX "$INSTDIR\downloads\x"
  RMDir /r "$ArcX"
!macroend
!macro EtrtxMember PATH MEMBER SIZE SHA
  StrCpy $pPath "${PATH}"
  StrCpy $pMember "${MEMBER}"
  StrCpy $pSize "${SIZE}"
  StrCpy $pSha "${SHA}"
  Call DoMember
!macroend
!macro EtrtxTree PATH MEMBER CHECK SHA N
  StrCpy $pPath "${PATH}"
  StrCpy $pMember "${MEMBER}"
  StrCpy $pCheck "${CHECK}"
  StrCpy $pSha "${SHA}"
  Call DoTree
!macroend
!macro EtrtxArchiveDone
  RMDir /r "$ArcX"
  ${If} $Keep == ""
    StrCpy $0 "$INSTDIR\downloads\"
    StrLen $1 $0
    StrCpy $2 $ArcFile $1
    ${If} $2 == $0
      Delete "$ArcFile"
    ${EndIf}
  ${EndIf}
!macroend

; ---- sections -------------------------------------------------------------------------------------------------
Section "ETL-RTX" SecMain
  SectionIn RO
  AddSize ${ETRTX_DATA_KB}
  SetOutPath "$INSTDIR"
  File /r "${STAGE}\*.*"
  CreateDirectory "$INSTDIR\etmain"
  CreateDirectory "$INSTDIR\legacy"
  CreateDirectory "$INSTDIR\etlengine\etlhome\etmain"
  WriteRegStr HKCU "Software\ETL-RTX" "InstallDir" "$INSTDIR"
  WriteUninstaller "$INSTDIR\uninstall.exe"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\ETL-RTX" "DisplayName" "ETL-RTX ${VERSION}"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\ETL-RTX" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\ETL-RTX" "UninstallString" "$\"$INSTDIR\uninstall.exe$\""
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\ETL-RTX" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\ETL-RTX" "DisplayIcon" "$INSTDIR\q2rtx.exe"
  WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\ETL-RTX" "NoModify" 1
  WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\ETL-RTX" "NoRepair" 1
  CreateDirectory "$SMPROGRAMS\ETL-RTX"
  CreateShortcut "$SMPROGRAMS\ETL-RTX\ETL-RTX - play (6 bots).lnk" "$INSTDIR\play.bat" "" "$INSTDIR\q2rtx.exe" 0
  CreateShortcut "$SMPROGRAMS\ETL-RTX\ETL-RTX - walk (no bots).lnk" "$INSTDIR\walk.bat" "" "$INSTDIR\q2rtx.exe" 0
  CreateShortcut "$SMPROGRAMS\ETL-RTX\ETL-RTX folder.lnk" "$INSTDIR"
  CreateShortcut "$SMPROGRAMS\ETL-RTX\README.lnk" "$INSTDIR\README.txt"
  CreateShortcut "$SMPROGRAMS\ETL-RTX\Uninstall.lnk" "$INSTDIR\uninstall.exe"
  CreateShortcut "$DESKTOP\ETL-RTX.lnk" "$INSTDIR\play.bat" "" "$INSTDIR\q2rtx.exe" 0
SectionEnd

Section "Game data (downloaded and checked)" SecData
  ${If} $NoData != ""
    DetailPrint "/NODATA: data files not fetched"
    Return
  ${EndIf}
  StrCpy $Missing ""
  StrCpy $Cancelled ""
  ; Windows' own tools (64-bit ones through Sysnative: this setup is a 32-bit program)
  StrCpy $Curl ""
  StrCpy $Tar ""
  ${If} ${FileExists} "$WINDIR\Sysnative\curl.exe"
    StrCpy $Curl "$WINDIR\Sysnative\curl.exe"
  ${ElseIf} ${FileExists} "$SYSDIR\curl.exe"
    StrCpy $Curl "$SYSDIR\curl.exe"
  ${EndIf}
  ${If} ${FileExists} "$WINDIR\Sysnative\tar.exe"
    StrCpy $Tar "$WINDIR\Sysnative\tar.exe"
  ${ElseIf} ${FileExists} "$SYSDIR\tar.exe"
    StrCpy $Tar "$SYSDIR\tar.exe"
  ${EndIf}
  DetailPrint "curl.exe: $Curl   tar.exe: $Tar"
  ; an ET install for pak0-2 (as ET: Legacy's own installer looks)
  SetRegView 32
  ReadRegStr $EtVanilla HKLM "Software\Activision\Wolfenstein - Enemy Territory" "InstallPath"
  ReadRegStr $EtLegacy HKLM "SOFTWARE\ETLegacy" "InstallPath"
  ${If} $EtLegacy == ""
    SetRegView 64
    ReadRegStr $EtLegacy HKLM "SOFTWARE\ETLegacy" "InstallPath"
  ${EndIf}
  SetRegView default
  ${If} $EtVanilla != ""
    DetailPrint "Wolfenstein: Enemy Territory found: $EtVanilla"
  ${EndIf}
  ${If} $EtLegacy != ""
    DetailPrint "ET: Legacy found: $EtLegacy"
  ${EndIf}
  !insertmacro EtrtxAllSteps
  RMDir "$INSTDIR\downloads"
  ${If} $Missing != ""
    DetailPrint "NOT complete, still missing:$Missing"
    MessageBox MB_ICONEXCLAMATION|MB_OK "Some data files could not be fetched:$Missing$\r$\n$\r$\nETL-RTX cannot start without them. Run this setup again later (it only fetches what is missing), or download them by hand (INSTALL.md) and run setup with /LOCAL=<folder>." /SD IDOK
    SetErrorLevel 3
  ${Else}
    DetailPrint "All data files are in place and checked."
  ${EndIf}
SectionEnd

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "ETL-RTX needs 64-bit Windows."
    Abort
  ${EndIf}
  ${GetParameters} $0
  ClearErrors
  ${GetOptions} $0 "/LOCAL=" $LocalDir
  ${If} ${Errors}
    StrCpy $LocalDir ""
  ${EndIf}
  ClearErrors
  ${GetOptions} $0 "/ETDIR=" $EtDir
  ${If} ${Errors}
    StrCpy $EtDir ""
  ${EndIf}
  ClearErrors
  ${GetOptions} $0 "/KEEP" $1
  ${IfNot} ${Errors}
    StrCpy $Keep 1
  ${EndIf}
  ClearErrors
  ${GetOptions} $0 "/NODATA" $1
  ${IfNot} ${Errors}
    StrCpy $NoData 1
  ${EndIf}
FunctionEnd

; removes what setup put there; keeps etlengine\etlhome (ET's config, logs and your GUID etkey) and %LOCALAPPDATA%\ETL-RTX
Section "Uninstall"
  RMDir /r "$INSTDIR\baseq2"
  RMDir /r "$INSTDIR\etmain"
  RMDir /r "$INSTDIR\legacy"
  RMDir /r "$INSTDIR\legacy_eg"
  RMDir /r "$INSTDIR\licences"
  RMDir /r "$INSTDIR\tools"
  RMDir /r "$INSTDIR\downloads"
  RMDir /r "$INSTDIR\etlengine\etlhome\omni-bot"
  Delete "$INSTDIR\etlengine\etlengine.dll"
  Delete "$INSTDIR\q2rtx.exe"
  Delete "$INSTDIR\q2rtxded.exe"
  Delete "$INSTDIR\nvngx_dlss.dll"
  Delete "$INSTDIR\nvngx_dlssd.dll"
  Delete "$INSTDIR\nvngx_dlssg.dll"
  Delete "$INSTDIR\play.bat"
  Delete "$INSTDIR\walk.bat"
  Delete "$INSTDIR\play_online.bat"
  Delete "$INSTDIR\README.txt"
  Delete "$INSTDIR\INSTALL.md"
  Delete "$INSTDIR\CREDITS.txt"
  Delete "$INSTDIR\VERSION.txt"
  Delete "$INSTDIR\etrtx_manifest.json"
  Delete "$INSTDIR\uninstall.exe"
  RMDir "$INSTDIR\etlengine\etlhome"
  RMDir "$INSTDIR\etlengine"
  RMDir "$INSTDIR"
  RMDir /r "$SMPROGRAMS\ETL-RTX"
  Delete "$DESKTOP\ETL-RTX.lnk"
  DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\ETL-RTX"
  DeleteRegKey HKCU "Software\ETL-RTX"
SectionEnd
