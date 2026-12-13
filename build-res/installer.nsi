; Afar Windows release installer (NSIS MUI2, BotFlow-aligned design & atomic transaction).
Unicode True
ManifestDPIAware true
SetCompressor /SOLID lzma

!ifndef APP_VERSION
  !error "APP_VERSION is required"
!endif
!ifndef STAGE_DIR
  !error "STAGE_DIR is required"
!endif
!ifndef OUT_FILE
  !error "OUT_FILE is required"
!endif
!ifndef HAS_VDD
  !define HAS_VDD "0"
!endif

!define APP_NAME "Afar"
!define APP_ID "com.afar.host"
!define APP_EXE "afar-agent.exe"
!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APP_ID}"

Name "${APP_NAME} ${APP_VERSION}"
OutFile "${OUT_FILE}"
VIProductVersion "${APP_VERSION}.0"
VIAddVersionKey /LANG=2052 "ProductName" "${APP_NAME}"
VIAddVersionKey /LANG=2052 "FileDescription" "${APP_NAME} 安装程序"
VIAddVersionKey /LANG=2052 "FileVersion" "${APP_VERSION}.0"
VIAddVersionKey /LANG=2052 "ProductVersion" "${APP_VERSION}"
VIAddVersionKey /LANG=2052 "CompanyName" "Afar"
VIAddVersionKey /LANG=2052 "LegalCopyright" "Afar Contributors"
InstallDir "$LOCALAPPDATA\Programs\${APP_NAME}"
InstallDirRegKey HKCU "${UNINST_KEY}" "InstallLocation"
RequestExecutionLevel user
BrandingText "${APP_NAME} ${APP_VERSION}"

ShowInstDetails show
ShowUninstDetails show

!include "MUI2.nsh"
!define MUI_ABORTWARNING
!define MUI_ICON "icon.ico"
!define MUI_UNICON "icon.ico"
!define MUI_HEADERIMAGE
!define MUI_HEADERIMAGE_BITMAP "installer-header.bmp"
!define MUI_HEADERIMAGE_UNBITMAP "installer-header.bmp"
!define MUI_WELCOMEFINISHPAGE_BITMAP "installer-sidebar.bmp"
!define MUI_UNWELCOMEFINISHPAGE_BITMAP "installer-sidebar.bmp"

!define MUI_FINISHPAGE_RUN "$INSTDIR\${APP_EXE}"
!define MUI_FINISHPAGE_RUN_TEXT "立即运行 Afar"
!define MUI_CUSTOMFUNCTION_ABORT FailedOrCancelled

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "SimpChinese"

Var CreateDesktop
Var InstallService
Var InstallVdd
Var TxnExit
Var PsExe

!macro RunTransaction mode
  ClearErrors
  SetOutPath "$PLUGINSDIR"
  File /oname=installer-transaction.ps1 "installer-transaction.ps1"
  IfErrors txn_extract_error_${mode}
  StrCpy $PsExe "$SYSDIR\WindowsPowerShell\v1.0\powershell.exe"
  IfFileExists "$WINDIR\Sysnative\WindowsPowerShell\v1.0\powershell.exe" 0 +2
    StrCpy $PsExe "$WINDIR\Sysnative\WindowsPowerShell\v1.0\powershell.exe"
  nsExec::ExecToStack /TIMEOUT=180000 '"$PsExe" -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$PLUGINSDIR\installer-transaction.ps1" -Mode ${mode} -InstallDir "$INSTDIR" -Payload "$PLUGINSDIR\payload" -DesktopShortcut "$CreateDesktop" -InstallService "$InstallService" -InstallVdd "$InstallVdd" -AppVersion "${APP_VERSION}"'
  Pop $TxnExit
  Pop $0
  StrCmp $0 "" +2
    DetailPrint "$0"
  StrCmp $TxnExit "0" txn_done_${mode}
  StrCmp $TxnExit "error" txn_unknown_${mode}
  StrCmp $TxnExit "timeout" txn_unknown_${mode}
  SetErrorLevel $TxnExit
  Abort "Afar 操作失败（错误 $TxnExit）。详细信息见安装日志。"
txn_unknown_${mode}:
  SetErrorLevel 25
  Abort "Afar 安装事务未完成，下次启动安装器会尝试恢复。"
txn_extract_error_${mode}:
  SetErrorLevel 22
  Abort "无法释放安装事务文件。"
txn_done_${mode}:
!macroend

Function .onInit
  StrCpy $CreateDesktop "0"
  StrCpy $InstallService "0"
  StrCpy $InstallVdd "0"
  StrCpy $TxnExit "0"
FunctionEnd

Function FailedOrCancelled
  StrCmp $TxnExit "0" 0 +2
    SetErrorLevel 1
FunctionEnd

Section "Afar 核心程序" SecMain
  SectionIn RO
  InitPluginsDir
  ClearErrors
  SetOutPath "$PLUGINSDIR\payload"
  DetailPrint "正在释放并暂存 Afar 核心程序。"
  File /r "${STAGE_DIR}\*.*"
  IfErrors extract_failed
  WriteUninstaller "$PLUGINSDIR\payload\Uninstall Afar.exe"
  IfErrors extract_failed
  Goto extract_done
extract_failed:
  StrCpy $TxnExit "22"
  SetErrorLevel 22
  Abort "安装文件暂存失败。"
extract_done:
SectionEnd

Section /o "安装 Afar 系统服务（穿透 UAC 与锁屏）" SecService
  StrCpy $InstallService "1"
SectionEnd

Section /o "安装 Afar 虚拟显示器（支持合盖无屏与扩展副屏）" SecVdd
  StrCpy $InstallVdd "1"
SectionEnd

Section /o "创建桌面快捷方式" SecDesktopShortcut
  StrCpy $CreateDesktop "1"
SectionEnd

Section "-Commit"
  !insertmacro RunTransaction Install
  DetailPrint "Afar 安装完成，用户数据已保留。"
SectionEnd

LangString DESC_SecMain ${LANG_SIMPCHINESE} "安装 Afar Windows 被控端核心程序与系统托盘（必需）。"
LangString DESC_SecService ${LANG_SIMPCHINESE} "注册并启动 AfarService 系统服务，支持 UAC 弹窗与锁屏界面远程操控（需管理员授权）。"
!if "${HAS_VDD}" == "1"
  LangString DESC_SecVdd ${LANG_SIMPCHINESE} "安装 AfarVDD 虚拟显示驱动（UMDF2 IddCx，支持合盖无屏与扩展副屏；需管理员授权，未获公开 EV/WHQL 签名前仅适用于已启用测试签名或已信任发布者证书的环境）。"
!else
  LangString DESC_SecVdd ${LANG_SIMPCHINESE} "安装 AfarVDD 虚拟显示驱动（当前包未内置驱动时将自动跳过，不影响核心程序与系统服务安装）。"
!endif
LangString DESC_SecDesktopShortcut ${LANG_SIMPCHINESE} "在桌面创建 Afar 启动快捷方式（默认不勾选）。"

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecMain} $(DESC_SecMain)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecService} $(DESC_SecService)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecVdd} $(DESC_SecVdd)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDesktopShortcut} $(DESC_SecDesktopShortcut)
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Section "Uninstall"
  InitPluginsDir
  StrCpy $CreateDesktop "0"
  StrCpy $InstallService "0"
  StrCpy $InstallVdd "0"
  StrCpy $TxnExit "0"
  !insertmacro RunTransaction Uninstall
SectionEnd
