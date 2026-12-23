;NSIS Modern User Interface

; One installer for each build: makensis makes diffractor-setup.exe, with the 64-bit program, and /DARCH=x86
; diffractor-setup-x86.exe, with the 32-bit one. Each installs on its own Windows alone, as the one installer that
; carried both chose, and an update fetches the one for the Windows it runs on.
!ifndef ARCH
!define ARCH "x64"
!endif

!define PRODUCT_NAME "Diffractor"
!define PRODUCT32_EXE "diffractor32.exe"
!define PRODUCT64_EXE "diffractor64.exe"

!if "${ARCH}" == "x64"
!define SETUP_FILE "diffractor-setup.exe"
!define ARCH_EXE "${PRODUCT64_EXE}"
!define OTHER_EXE "${PRODUCT32_EXE}"
; KB, as reported by Add/Remove Programs: the program and the data beside it.
!define ESTIMATED_SIZE 96000
!else if "${ARCH}" == "x86"
!define SETUP_FILE "diffractor-setup-x86.exe"
!define ARCH_EXE "${PRODUCT32_EXE}"
!define OTHER_EXE "${PRODUCT64_EXE}"
!define ESTIMATED_SIZE 82000
!else
!error "Define ARCH as x64 or x86."
!endif
!define PRODUCT_PUBLISHER "Diffractor"
!define BUILD_NUM "1319"
!define PRODUCT_VERSION "1.28.0"
!define FILE_VERSION "1.28.0.${BUILD_NUM}"
!define PRODUCT_WEB_SITE "https://www.diffractor.com/"
!define PRODUCT_STARTMENU_REGVAL "NSIS:StartMenuDir"
!define PRODUCT_UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\${PRODUCT_NAME}"
!define PRODUCT_SETTINGS_KEY "Software\${PRODUCT_NAME}"
!define PRODUCT_DEFAULT_DIR_KEY "${PRODUCT_SETTINGS_KEY}\InstallDir"
!define PRODUCT_UNINST_ROOT_KEY "HKCU"

; Language Selection Dialog Settings
!define MUI_LANGDLL_REGISTRY_ROOT "${PRODUCT_UNINST_ROOT_KEY}"
!define MUI_LANGDLL_REGISTRY_KEY "${PRODUCT_UNINST_KEY}"
!define MUI_LANGDLL_REGISTRY_VALUENAME "NSIS:Language"
!define MUI_PAGE_CUSTOMFUNCTION_SHOW MyWelcomeShowCallback

Unicode True

;--------------------------------
;Include Modern UI

!include nsDialogs.nsh
!include MUI2.nsh
!include WinMessages.nsh 
!include WinVer.nsh
!include FileFunc.nsh
!include StrFunc.nsh
!include x64.nsh

${StrStr} # Supportable for Install Sections and Functions
 
; A starting or exiting copy may have no window. Check the existing files
; without creating or truncating either one before any payload is changed.
!macro CheckExecutable EXE
  ${If} ${FileExists} "$INSTDIR\${EXE}"
    System::Call 'kernel32::CreateFileW(w "$INSTDIR\${EXE}", i 0x40000000, i 0, p 0, i 3, i 0, p 0) p.r1'
    StrCmp $1 -1 locked
    System::Call 'kernel32::CloseHandle(p r1)'
  ${EndIf}
!macroend

; A window can disappear before the process releases the executable. Hold the
; process handle across the close request, and never force a refused close.
!macro CloseDiffractor PREFIX
Function ${PREFIX}CloseProgram
  Push $0
  Push $1
  Push $2
  scan:
    FindWindow $0 "DIFF_MAIN"
    StrCmp $0 0 0 found
    FindWindow $0 "LIBDESKTOP_MAIN_diffractor"
    StrCmp $0 0 0 found
    FindWindow $0 "libdesktop_next_diffractor"
    StrCmp $0 0 preflight
  found:
    System::Call 'user32::GetWindowThreadProcessId(p r0, *i .r1) i.r2'
    StrCmp $2 0 scan
    System::Call 'kernel32::OpenProcess(i 0x00100000, i 0, i r1) p.r2'
    StrCmp $2 0 blocked
    System::Call 'user32::PostMessageW(p r0, i ${WM_CLOSE}, p 0, p 0) i.r1'
  wait:
    System::Call 'kernel32::WaitForSingleObject(p r2, i 5000) i.r1'
    StrCmp $1 0 exited
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "Please save your work and close Diffractor before continuing." /SD IDCANCEL IDRETRY wait
    System::Call 'kernel32::CloseHandle(p r2)'
    Abort
  exited:
    System::Call 'kernel32::CloseHandle(p r2)'
    Goto scan
  blocked:
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "Could not wait for Diffractor to exit. Please close it before continuing." /SD IDCANCEL IDRETRY scan
    Abort
  preflight:
    !insertmacro CheckExecutable "${PRODUCT32_EXE}"
    !insertmacro CheckExecutable "${PRODUCT64_EXE}"
    Goto done
  locked:
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "Cannot replace the program in $INSTDIR. Close Diffractor and check that the folder is writable." /SD IDCANCEL IDRETRY scan
    Abort
  done:
  Pop $2
  Pop $1
  Pop $0
FunctionEnd
!macroend


;--------------------------------

!ifdef SHCNE_ASSOCCHANGED
!undef SHCNE_ASSOCCHANGED
!endif
!define SHCNE_ASSOCCHANGED 0x08000000

!ifdef SHCNF_FLUSH
!undef SHCNF_FLUSH
!endif
!define SHCNF_FLUSH        0x1000

!ifdef SHCNF_IDLIST
!undef SHCNF_IDLIST
!endif
!define SHCNF_IDLIST       0x0000

!macro UPDATEFILEASSOC
  IntOp $1 ${SHCNE_ASSOCCHANGED} | 0
  IntOp $0 ${SHCNF_IDLIST} | ${SHCNF_FLUSH}
; Using the system.dll plugin to call the SHChangeNotify Win32 API function so we
; can update the shell.
  System::Call "shell32::SHChangeNotify(i,i,i,i) (${SHCNE_ASSOCCHANGED}, $0, 0, 0)"
!macroend

; Diffractor in Explorer's Open With list for one extension, and out of it again.
!macro OPEN_WITH EXT
	WriteRegStr HKCU "Software\Classes\${EXT}\OpenWithProgids" "${PRODUCT_NAME}" ""
	WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\${EXT}\OpenWithProgids" "${PRODUCT_NAME}" ""
!macroend

!macro UN_OPEN_WITH EXT
	DeleteRegValue HKCU "Software\Classes\${EXT}\OpenWithProgids" "${PRODUCT_NAME}"
	DeleteRegValue HKCU "Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\${EXT}\OpenWithProgids" "${PRODUCT_NAME}"
!macroend

; The types Diffractor is offered for: the Store package's (exe\AppxManifest.xml), and .jpe, which it never had.
; Every format Edit and Convert write is among them, so a copy saved as AVIF or JPEG XL opens as its original did.
!macro OPEN_WITH_TYPES ACTION
	!insertmacro ${ACTION} ".arw"
	!insertmacro ${ACTION} ".avi"
	!insertmacro ${ACTION} ".avif"
	!insertmacro ${ACTION} ".bmp"
	!insertmacro ${ACTION} ".cr2"
	!insertmacro ${ACTION} ".cr3"
	!insertmacro ${ACTION} ".dng"
	!insertmacro ${ACTION} ".gif"
	!insertmacro ${ACTION} ".heic"
	!insertmacro ${ACTION} ".heif"
	!insertmacro ${ACTION} ".jpe"
	!insertmacro ${ACTION} ".jpeg"
	!insertmacro ${ACTION} ".jpg"
	!insertmacro ${ACTION} ".jxl"
	!insertmacro ${ACTION} ".m4a"
	!insertmacro ${ACTION} ".mkv"
	!insertmacro ${ACTION} ".mov"
	!insertmacro ${ACTION} ".mp3"
	!insertmacro ${ACTION} ".mp4"
	!insertmacro ${ACTION} ".nef"
	!insertmacro ${ACTION} ".png"
	!insertmacro ${ACTION} ".tif"
	!insertmacro ${ACTION} ".tiff"
	!insertmacro ${ACTION} ".webp"
!macroend

;--------------------------------
;General

Name "${PRODUCT_NAME}"
Caption "${PRODUCT_NAME} ${PRODUCT_VERSION} Setup"
BrandingText "${PRODUCT_NAME} ${PRODUCT_VERSION}.${BUILD_NUM}"

OutFile "..\${SETUP_FILE}"
InstallDir "$LOCALAPPDATA\${PRODUCT_NAME}"
InstallDirRegKey HKCU "${PRODUCT_DEFAULT_DIR_KEY}" ""
ShowInstDetails show
ShowUnInstDetails show
SetCompressor /SOLID /FINAL lzma
SetCompressorDictSize 128
Icon "Diffractor.ico"
XPStyle on
RequestExecutionLevel user

!insertmacro CloseDiffractor "."
!insertmacro CloseDiffractor "un."

VIProductVersion "${FILE_VERSION}"
VIAddVersionKey ProductName "${PRODUCT_NAME}"
VIAddVersionKey ProductVersion "${FILE_VERSION}"
VIAddVersionKey CompanyName "${PRODUCT_PUBLISHER}"
VIAddVersionKey CompanyWebsite "${PRODUCT_WEB_SITE}"
VIAddVersionKey FileVersion "${FILE_VERSION}"
VIAddVersionKey FileDescription ""
VIAddVersionKey LegalCopyright "Copyright (C) 2026 Zac Walker"



;--------------------------------
;Interface Settings

;Show all languages, despite user's codepage
!define MUI_LANGDLL_ALLLANGUAGES

!define MUI_ABORTWARNING
; tools\generate_icon.py draws these from the logo: the logo at the right of the inner pages' header, and the
; welcome and finish pages' panel - the compare view's two panes over the logo lit from behind - for both the
; installer and the uninstaller.
!define MUI_ICON "Diffractor.ico"
!define MUI_UNICON "Diffractor.ico"
!define MUI_HEADERIMAGE
!define MUI_HEADERIMAGE_BITMAP "installer-header.bmp"
!define MUI_HEADERIMAGE_BITMAP_NOSTRETCH
!define MUI_HEADERIMAGE_RIGHT
!define MUI_WELCOMEFINISHPAGE_BITMAP "installer-welcome.bmp"
!define MUI_UNWELCOMEFINISHPAGE_BITMAP "installer-welcome.bmp"
; The components page holds one choice, whose tick box says what it is.
!define MUI_COMPONENTSPAGE_NODESC



;--------------------------------
;Pages

!insertmacro MUI_PAGE_WELCOME
; A notice rather than an agreement: the MPL asks nothing of someone who only runs the program.
!define MUI_PAGE_HEADER_TEXT "$(LICENCE_HEADER)"
!define MUI_PAGE_HEADER_SUBTEXT "$(LICENCE_SUBHEADER)"
!define MUI_LICENSEPAGE_TEXT_TOP "$(LICENCE_TOP)"
!define MUI_LICENSEPAGE_TEXT_BOTTOM "$(^ClickNext)"
!define MUI_LICENSEPAGE_BUTTON "$(^NextBtn)"
!insertmacro MUI_PAGE_LICENSE "License.txt"
; Diffractor in Explorer's right-click menu, a tick box (#166).
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_FUNCTION "StartDiffractor"
!insertmacro MUI_PAGE_FINISH
  
!insertmacro MUI_UNPAGE_WELCOME
;!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_UNPAGE_FINISH 

;--------------------------------
;Languages

!insertmacro MUI_LANGUAGE "English" ; The first language is the default language
!insertmacro MUI_LANGUAGE "Czech"
!insertmacro MUI_LANGUAGE "German"
!insertmacro MUI_LANGUAGE "Spanish"
!insertmacro MUI_LANGUAGE "French"
!insertmacro MUI_LANGUAGE "Italian"
!insertmacro MUI_LANGUAGE "Japanese"
!insertmacro MUI_LANGUAGE "Korean"
!insertmacro MUI_LANGUAGE "Polish"
!insertmacro MUI_LANGUAGE "PortugueseBR"
!insertmacro MUI_LANGUAGE "Russian"
!insertmacro MUI_LANGUAGE "Turkish"
!insertmacro MUI_LANGUAGE "Ukrainian"
!insertmacro MUI_LANGUAGE "SimpChinese"

LangString WELCOME_TEXT ${LANG_ENGLISH} "Superfast searching, viewing and comparing of photos or videos.$\r$\n$\r$\nOptimized for your graphics card and PC."
LangString WELCOME_TEXT ${LANG_CZECH} "Lehká správa fotografií a médií.$\r$\n$\r$\nOptimalizováno pro vaši grafickou kartu a PC."
LangString WELCOME_TEXT ${LANG_GERMAN} "Superschnelle Suche, Betrachtung und Vergleich von Fotos oder Videos.$\r$\n$\r$\nOptimiert für Ihre Grafikkarte und Ihren PC."
LangString WELCOME_TEXT ${LANG_SPANISH} "Búsqueda, visualización y comparación ultrarrápidas de fotos o vídeos.$\r$\n$\r$\nOptimizado para su tarjeta gráfica y su PC."
LangString WELCOME_TEXT ${LANG_FRENCH} "Recherche, affichage et comparaison ultrarapides de photos ou de vidéos.$\r$\n$\r$\nOptimisé pour votre carte graphique et votre PC."
LangString WELCOME_TEXT ${LANG_ITALIAN} "Ricerca, visualizzazione e confronto velocissimi di foto o video.$\r$\n$\r$\nOttimizzato per la scheda grafica e il PC."
LangString WELCOME_TEXT ${LANG_JAPANESE} "写真やビデオを超高速で検索、表示、比較します。$\r$\n$\r$\nグラフィックス カードと PC に合わせて最適化されています。"
LangString WELCOME_TEXT ${LANG_KOREAN} "사진과 비디오를 매우 빠르게 검색하고 보고 비교하세요.$\r$\n$\r$\n그래픽 카드와 PC에 최적화되어 있습니다."
LangString WELCOME_TEXT ${LANG_POLISH} "Błyskawiczne wyszukiwanie, wyświetlanie i porównywanie zdjęć oraz filmów.$\r$\n$\r$\nZoptymalizowano pod kątem karty graficznej i komputera."
LangString WELCOME_TEXT ${LANG_PORTUGUESEBR} "Pesquisa, visualização e comparação ultrarrápidas de fotos ou vídeos.$\r$\n$\r$\nOtimizado para sua placa de vídeo e seu PC."
LangString WELCOME_TEXT ${LANG_RUSSIAN} "Сверхбыстрый поиск, просмотр и сравнение фотографий и видео.$\r$\n$\r$\nОптимизировано для вашей видеокарты и компьютера."
LangString WELCOME_TEXT ${LANG_TURKISH} "Fotoğraf ve videolarda son derece hızlı arama, görüntüleme ve karşılaştırma.$\r$\n$\r$\nEkran kartınız ve bilgisayarınız için optimize edilmiştir."
LangString WELCOME_TEXT ${LANG_UKRAINIAN} "Надшвидкий пошук, перегляд і порівняння фотографій та відео.$\r$\n$\r$\nОптимізовано для вашої відеокарти та комп’ютера."
LangString WELCOME_TEXT ${LANG_SIMPCHINESE} "超快速搜索、查看和比较照片或视频。$\r$\n$\r$\n针对您的显卡和电脑进行了优化。"

LangString APP_LANG ${LANG_ENGLISH} "en"
LangString APP_LANG ${LANG_CZECH} "cs"
LangString APP_LANG ${LANG_GERMAN} "de"
LangString APP_LANG ${LANG_SPANISH} "es"
LangString APP_LANG ${LANG_FRENCH} "fr"
LangString APP_LANG ${LANG_ITALIAN} "it"
LangString APP_LANG ${LANG_JAPANESE} "ja"
LangString APP_LANG ${LANG_KOREAN} "ko"
LangString APP_LANG ${LANG_POLISH} "pl"
LangString APP_LANG ${LANG_PORTUGUESEBR} "pt"
LangString APP_LANG ${LANG_RUSSIAN} "ru"
LangString APP_LANG ${LANG_TURKISH} "tr"
LangString APP_LANG ${LANG_UKRAINIAN} "uk"
LangString APP_LANG ${LANG_SIMPCHINESE} "zh"

LangString LICENCE_HEADER ${LANG_ENGLISH} "License"
LangString LICENCE_HEADER ${LANG_CZECH} "Licence"
LangString LICENCE_HEADER ${LANG_GERMAN} "Lizenz"
LangString LICENCE_HEADER ${LANG_SPANISH} "Licencia"
LangString LICENCE_HEADER ${LANG_FRENCH} "Licence"
LangString LICENCE_HEADER ${LANG_ITALIAN} "Licenza"
LangString LICENCE_HEADER ${LANG_JAPANESE} "ライセンス"
LangString LICENCE_HEADER ${LANG_KOREAN} "라이선스"
LangString LICENCE_HEADER ${LANG_POLISH} "Licencja"
LangString LICENCE_HEADER ${LANG_PORTUGUESEBR} "Licença"
LangString LICENCE_HEADER ${LANG_RUSSIAN} "Лицензия"
LangString LICENCE_HEADER ${LANG_TURKISH} "Lisans"
LangString LICENCE_HEADER ${LANG_UKRAINIAN} "Ліцензія"
LangString LICENCE_HEADER ${LANG_SIMPCHINESE} "许可证"

LangString LICENCE_SUBHEADER ${LANG_ENGLISH} "Diffractor is free software under the Mozilla Public License 2.0."
LangString LICENCE_SUBHEADER ${LANG_CZECH} "Diffractor je svobodný software pod licencí Mozilla Public License 2.0."
LangString LICENCE_SUBHEADER ${LANG_GERMAN} "Diffractor ist freie Software unter der Mozilla Public License 2.0."
LangString LICENCE_SUBHEADER ${LANG_SPANISH} "Diffractor es software libre bajo la Mozilla Public License 2.0."
LangString LICENCE_SUBHEADER ${LANG_FRENCH} "Diffractor est un logiciel libre sous Mozilla Public License 2.0."
LangString LICENCE_SUBHEADER ${LANG_ITALIAN} "Diffractor è software libero con licenza Mozilla Public License 2.0."
LangString LICENCE_SUBHEADER ${LANG_JAPANESE} "Diffractor は Mozilla Public License 2.0 に基づくフリー ソフトウェアです。"
LangString LICENCE_SUBHEADER ${LANG_KOREAN} "Diffractor는 Mozilla Public License 2.0에 따른 자유 소프트웨어입니다."
LangString LICENCE_SUBHEADER ${LANG_POLISH} "Diffractor jest wolnym oprogramowaniem na licencji Mozilla Public License 2.0."
LangString LICENCE_SUBHEADER ${LANG_PORTUGUESEBR} "O Diffractor é software livre sob a Mozilla Public License 2.0."
LangString LICENCE_SUBHEADER ${LANG_RUSSIAN} "Diffractor — свободное программное обеспечение под лицензией Mozilla Public License 2.0."
LangString LICENCE_SUBHEADER ${LANG_TURKISH} "Diffractor, Mozilla Public License 2.0 kapsamında özgür bir yazılımdır."
LangString LICENCE_SUBHEADER ${LANG_UKRAINIAN} "Diffractor — вільне програмне забезпечення за ліцензією Mozilla Public License 2.0."
LangString LICENCE_SUBHEADER ${LANG_SIMPCHINESE} "Diffractor 是基于 Mozilla Public License 2.0 的自由软件。"

LangString LICENCE_TOP ${LANG_ENGLISH} "Press Page Down to read the rest."
LangString LICENCE_TOP ${LANG_CZECH} "Zbytek si přečtete stisknutím klávesy Page Down."
LangString LICENCE_TOP ${LANG_GERMAN} "Mit Bild-ab lesen Sie den Rest."
LangString LICENCE_TOP ${LANG_SPANISH} "Pulse Av Pág para leer el resto."
LangString LICENCE_TOP ${LANG_FRENCH} "Appuyez sur Page suivante pour lire la suite."
LangString LICENCE_TOP ${LANG_ITALIAN} "Premere Pag giù per leggere il resto."
LangString LICENCE_TOP ${LANG_JAPANESE} "続きを読むには Page Down キーを押してください。"
LangString LICENCE_TOP ${LANG_KOREAN} "나머지를 읽으려면 Page Down 키를 누르세요."
LangString LICENCE_TOP ${LANG_POLISH} "Naciśnij Page Down, aby przeczytać resztę."
LangString LICENCE_TOP ${LANG_PORTUGUESEBR} "Pressione Page Down para ler o restante."
LangString LICENCE_TOP ${LANG_RUSSIAN} "Нажмите Page Down, чтобы прочитать остальное."
LangString LICENCE_TOP ${LANG_TURKISH} "Devamını okumak için Page Down tuşuna basın."
LangString LICENCE_TOP ${LANG_UKRAINIAN} "Натисніть Page Down, щоб прочитати решту."
LangString LICENCE_TOP ${LANG_SIMPCHINESE} "按 Page Down 键阅读其余部分。"

LangString EXPLORER_MENU ${LANG_ENGLISH} "Diffractor in Explorer's right-click menu"
LangString EXPLORER_MENU ${LANG_CZECH} "Diffractor v místní nabídce Průzkumníka"
LangString EXPLORER_MENU ${LANG_GERMAN} "Diffractor im Kontextmenü des Explorers"
LangString EXPLORER_MENU ${LANG_SPANISH} "Diffractor en el menú contextual del Explorador"
LangString EXPLORER_MENU ${LANG_FRENCH} "Diffractor dans le menu contextuel de l'Explorateur"
LangString EXPLORER_MENU ${LANG_ITALIAN} "Diffractor nel menu contestuale di Esplora file"
LangString EXPLORER_MENU ${LANG_JAPANESE} "エクスプローラーの右クリック メニューに Diffractor を表示"
LangString EXPLORER_MENU ${LANG_KOREAN} "파일 탐색기의 오른쪽 클릭 메뉴에 Diffractor 표시"
LangString EXPLORER_MENU ${LANG_POLISH} "Diffractor w menu kontekstowym Eksploratora"
LangString EXPLORER_MENU ${LANG_PORTUGUESEBR} "Diffractor no menu de contexto do Explorador"
LangString EXPLORER_MENU ${LANG_RUSSIAN} "Diffractor в контекстном меню Проводника"
LangString EXPLORER_MENU ${LANG_TURKISH} "Dosya Gezgini'nin sağ tıklama menüsünde Diffractor"
LangString EXPLORER_MENU ${LANG_UKRAINIAN} "Diffractor у контекстному меню Провідника"
LangString EXPLORER_MENU ${LANG_SIMPCHINESE} "在资源管理器右键菜单中显示 Diffractor"

;--------------------------------
;Reserve Files
  
;If you are using solid compression, files that are required before
;the actual installation should be stored first in the data block,
;because this will make your installer start faster.
  
!insertmacro MUI_RESERVEFILE_LANGDLL

Function .onInit
  ${IfNot} ${AtLeastWin7}
    MessageBox MB_OK "Sadly, Diffractor requires Windows 7 or above."
    Quit
  ${EndIf}

  ; The other Windows has an installer of its own, which diffractor.com offers.
!if "${ARCH}" == "x64"
  ${IfNot} ${RunningX64}
    MessageBox MB_YESNO|MB_ICONINFORMATION "This installer is for 64-bit Windows. Diffractor for 32-bit Windows is diffractor-setup-x86.exe.$\r$\n$\r$\nOpen diffractor.com to download it?" /SD IDNO IDNO wrong_windows
    ExecShell "open" "${PRODUCT_WEB_SITE}#download"
    Goto wrong_windows
  ${EndIf}
!else
  ${If} ${RunningX64}
    MessageBox MB_YESNO|MB_ICONINFORMATION "This installer is for 32-bit Windows. Diffractor for 64-bit Windows is diffractor-setup.exe.$\r$\n$\r$\nOpen diffractor.com to download it?" /SD IDNO IDNO wrong_windows
    ExecShell "open" "${PRODUCT_WEB_SITE}#download"
    Goto wrong_windows
  ${EndIf}
!endif
  Goto right_windows
wrong_windows:
  SetErrorLevel 1
  Quit
right_windows:

  ; Detect an existing installation so we can treat this run as an update.
  ; On an update we must NOT recreate the desktop shortcut: if the user has
  ; deleted it, recreating it on every update is unwanted (issue #173). The
  ; uninstall key is written on every install, so its presence means Diffractor
  ; is already installed.
  Var /GLOBAL IS_UPDATE
  StrCpy $IS_UPDATE "0"
  Var /GLOBAL EXISTING_INSTALL
  ReadRegStr $EXISTING_INSTALL SHCTX "${PRODUCT_UNINST_KEY}" "DisplayName"
  ${If} $EXISTING_INSTALL != ""
    StrCpy $IS_UPDATE "1"
  ${EndIf}

  Call InitExplorerMenu

  Var /GLOBAL DEF_LANG
  ReadRegStr $DEF_LANG HKCU "${PRODUCT_SETTINGS_KEY}" "lang"

  ${If} $DEF_LANG == "de"
	StrCpy $LANGUAGE 1031
  ${ElseIf} $DEF_LANG == "cs"
	StrCpy $LANGUAGE 1029
  ${ElseIf} $DEF_LANG == "es"
	StrCpy $LANGUAGE 1034
	${ElseIf} $DEF_LANG == "fr"
	StrCpy $LANGUAGE 1036
	${ElseIf} $DEF_LANG == "it"
	StrCpy $LANGUAGE 1040
  ${ElseIf} $DEF_LANG == "ja"
	StrCpy $LANGUAGE 1041
	${ElseIf} $DEF_LANG == "ko"
	StrCpy $LANGUAGE 1042
	${ElseIf} $DEF_LANG == "pl"
	StrCpy $LANGUAGE 1045
	${ElseIf} $DEF_LANG == "pt"
	StrCpy $LANGUAGE 1046
	${ElseIf} $DEF_LANG == "pt_BR"
	StrCpy $LANGUAGE 1046
	${ElseIf} $DEF_LANG == "ru"
	StrCpy $LANGUAGE 1049
	${ElseIf} $DEF_LANG == "tr"
	StrCpy $LANGUAGE 1055
	${ElseIf} $DEF_LANG == "uk"
	StrCpy $LANGUAGE 1058
	${ElseIf} $DEF_LANG == "zh"
	StrCpy $LANGUAGE 2052
	${ElseIf} $DEF_LANG == "zh_CN"
	StrCpy $LANGUAGE 2052
  ${EndIf}

  !insertmacro MUI_LANGDLL_DISPLAY
FunctionEnd
Function un.onInit
  !insertmacro MUI_LANGDLL_DISPLAY
FunctionEnd
Function .onInstSuccess
	${GetParameters} $1
	${StrStr} $0 $1 "/RR"
	${If} $0 != ""
		Exec "$INSTDIR\${ARCH_EXE}"
	${EndIf}
FunctionEnd
Function StartDiffractor
	Exec "$INSTDIR\${ARCH_EXE}"
FunctionEnd

Function MyWelcomeShowCallback
	SendMessage $mui.WelcomePage.Text ${WM_SETTEXT} 0 "STR:$(WELCOME_TEXT)"
FunctionEnd

;--------------------------------
;Installer Sections

Section "Diffractor"

	; Always installed: the components page shows it ticked and greyed, beside the choices that are not.
	SectionIn RO

	Var /GLOBAL PRODUCT_EXE
	StrCpy $PRODUCT_EXE "${ARCH_EXE}"

	Call .CloseProgram
    
	; Everything installed here is application data, never user data, and each release
	; expects its own copy of it. Overwriting only when newer let an update keep a stale
	; file whose timestamp happened not to be older - a stale location-places.txt silently
	; degrades place names to the legacy over-qualified form with nothing shown to the user.
	SetOverwrite on
	
	SetOutPath $INSTDIR\languages  
	File "..\exe\languages\*.po"

	SetOutPath $INSTDIR\dictionaries  
	File "..\exe\dictionaries\en_US.aff"
	File "..\exe\dictionaries\en_US.dic"

	SetOutPath $INSTDIR	
	File "..\exe\location-countries.txt"
	File "..\exe\location-places.txt"
	File "..\exe\location-states.txt"
	File "..\exe\diffractor-tools.json"

	; Diffractor is MPL-2.0; the LGPL libraries it links need their texts, and the GPL-3.0 the LGPL-3.0
	; incorporates, beside every copy, libaom its BSD licence and the AOM patent licence, and the
	; libfacedetection and SFace weights face search compiles in their licences. dd.ps1 desktop stages all
	; eight into exe\ before this is compiled.
	File "..\exe\LICENSE.txt"
	File "..\exe\COPYING.LGPLv3.txt"
	File "..\exe\COPYING.GPLv3.txt"
	File "..\exe\COPYING.LGPLv2.1.txt"
	File "..\exe\LICENSE.libaom.txt"
	File "..\exe\LICENSE.libtiff.txt"
	File "..\exe\LICENSE.X3F.txt"
	File "..\exe\PATENTS.libaom.txt"
	File "..\exe\LICENSE.libfacedetection.txt"
	File "..\exe\LICENSE.sface.txt"

	; The other build an earlier installer left - one installer carried both - would stay behind at its old version.
	Delete "$INSTDIR\${OTHER_EXE}"
	File "..\exe\${ARCH_EXE}"
		
    ${If} ${Silent}
        ; Dont add desktop icon if in silent mode
    ${Else}
		CreateShortCut "$STARTMENU\Programs\Diffractor.lnk" "$INSTDIR\$PRODUCT_EXE" "" "$INSTDIR\$PRODUCT_EXE" 0
		; Only create the desktop shortcut on a fresh install. On an update we must
		; not recreate it, otherwise a shortcut the user has deliberately deleted
		; keeps coming back after every update (issue #173).
		${If} $IS_UPDATE == "0"
			CreateShortCut "$DESKTOP\Diffractor.lnk" "$INSTDIR\$PRODUCT_EXE" "" "$INSTDIR\$PRODUCT_EXE" 0
		${EndIf}
	${EndIf}
  
	; Write the uninstall keys for Windows
	WriteRegStr SHCTX "${PRODUCT_UNINST_KEY}" "DisplayName" "${PRODUCT_NAME}"
	WriteRegStr SHCTX "${PRODUCT_UNINST_KEY}" "Publisher" "${PRODUCT_PUBLISHER}"
	WriteRegStr SHCTX "${PRODUCT_UNINST_KEY}" "DisplayIcon" "$INSTDIR\$PRODUCT_EXE"	
	WriteRegStr SHCTX "${PRODUCT_UNINST_KEY}" "URLInfoAbout" "${PRODUCT_WEB_SITE}"
	WriteRegStr SHCTX "${PRODUCT_UNINST_KEY}" "DisplayVersion" "${PRODUCT_VERSION}"
	WriteRegDWord SHCTX "${PRODUCT_UNINST_KEY}" "EstimatedSize" ${ESTIMATED_SIZE}
	WriteRegDWORD SHCTX "${PRODUCT_UNINST_KEY}" "NoModify" 1
	WriteRegDWORD SHCTX "${PRODUCT_UNINST_KEY}" "NoRepair" 1
	WriteRegStr SHCTX "${PRODUCT_UNINST_KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
	WriteRegStr SHCTX "${PRODUCT_UNINST_KEY}" "InstallLocation" "$\"$INSTDIR$\""
	
	WriteRegStr SHCTX "${PRODUCT_SETTINGS_KEY}" "" $INSTDIR	

	; Remove the legacy context-menu entry from older versions. It was registered under
	; the generic "Folder" class, which has no default verb; adding the first static verb
	; there promoted "diffractor" to the default double-click action and hijacked normal
	; folder navigation in Explorer (folders opened in Diffractor instead of opening).
	DeleteRegKey SHCTX "Software\Classes\Folder\shell\diffractor"

	WriteUninstaller "$INSTDIR\Uninstall.exe"

	!insertmacro OPEN_WITH_TYPES OPEN_WITH

	;WriteRegDWORD HKCU "Software\Classes\${PRODUCT_NAME}" "EditFlags" 65536
  
	WriteRegStr HKCU "Software\Classes\${PRODUCT_NAME}" "" "Diffractor"
	WriteRegStr HKCU "Software\Classes\${PRODUCT_NAME}" "FriendlyTypeName" "Diffractor"
	;WriteRegStr HKCU "Software\Classes\${PRODUCT_NAME}\DefaultIcon" "" "$INSTDIR\Clipboard.ico"
    WriteRegStr HKCU "Software\Classes\${PRODUCT_NAME}\shell\open\command" "" '"$INSTDIR\$PRODUCT_EXE" "%1"'

	WriteRegStr HKCU "${PRODUCT_SETTINGS_KEY}" "lang" "$(APP_LANG)"

	WriteRegStr HKCU "${PRODUCT_SETTINGS_KEY}" "install_lang" $LANGUAGE

SectionEnd

; Diffractor in Explorer's right-click menu (#166), the components page's tick box: InitExplorerMenu, below, ticks it
; or not before any page shows, and a silent install takes it as it was left.
Section "$(EXPLORER_MENU)" SEC_EXPLORER_MENU

	; Register the folder context-menu entry under the "Directory" class (file-system
	; folders). "Directory\shell" ships with its default verb set to "none", so this stays
	; a right-click entry only and never becomes the default double-click action.
	WriteRegStr SHCTX "Software\Classes\Directory\shell\diffractor" "" "Diffractor"
	WriteRegStr SHCTX "Software\Classes\Directory\shell\diffractor\command" "" '"$INSTDIR\$PRODUCT_EXE" "%1"'
	WriteRegStr SHCTX "Software\Classes\File\shell\diffractor" "" "Diffractor"
	WriteRegStr SHCTX "Software\Classes\File\shell\diffractor\command" "" '"$INSTDIR\$PRODUCT_EXE" "%1"'

SectionEnd

; Hidden, so it always runs, and last: the entries an earlier install wrote go once the tick box is cleared, and
; Explorer hears of every change made here.
Section "-Explorer"

	${IfNot} ${SectionIsSelected} ${SEC_EXPLORER_MENU}
		DeleteRegKey SHCTX "Software\Classes\Directory\shell\diffractor"
		DeleteRegKey SHCTX "Software\Classes\File\shell\diffractor"
	${EndIf}

	!insertmacro UPDATEFILEASSOC

SectionEnd

; The tick box starts ticked on a first install. An update keeps the entry only where it is still there, since
; clearing the tick box removes it, so the last choice stands - and so does an entry removed by other means.
; /EXPLORERMENU=0 or /EXPLORERMENU=1 decides instead, which is how a silent install chooses. Called by .onInit.
Function InitExplorerMenu
	${If} $IS_UPDATE == "1"
		ClearErrors
		ReadRegStr $0 SHCTX "Software\Classes\Directory\shell\diffractor" ""
		${If} ${Errors}
			!insertmacro UnselectSection ${SEC_EXPLORER_MENU}
		${EndIf}
	${EndIf}

	${GetParameters} $1
	ClearErrors
	${GetOptions} $1 "/EXPLORERMENU=" $0
	${IfNot} ${Errors}
		${If} $0 == "0"
			!insertmacro UnselectSection ${SEC_EXPLORER_MENU}
		${ElseIf} $0 == "1"
			!insertmacro SelectSection ${SEC_EXPLORER_MENU}
		${EndIf}
	${EndIf}
FunctionEnd

 
;--------------------------------
;Uninstaller Section

Section "Uninstall"

	Call un.CloseProgram

	; remove registry keys
	DeleteRegKey SHCTX "${PRODUCT_UNINST_KEY}"
	; PRODUCT_SETTINGS_KEY is NOT removed. SHCTX is HKCU here (RequestExecutionLevel user), and
	; HKCU\Software\Diffractor is where the app actually keeps every setting on a desktop install -
	; collection roots, favourite searches and tags, copyright fields, import and sync paths, panel
	; layout. Deleting it is the registry half of the same data loss the file list below avoids.
	DeleteRegKey SHCTX "Software\Classes\Directory\shell\diffractor"
	; Also remove the legacy "Folder\shell" entry written by older versions, which
	; hijacked the default folder double-click action (see install section for details).
	DeleteRegKey SHCTX "Software\Classes\Folder\shell\diffractor"
	DeleteRegKey SHCTX "Software\Classes\File\shell\diffractor"

	; The install also advertises Diffractor in Explorer's per-extension Open With list.
	; Without this it survives uninstall and keeps offering an application that is gone.
	!insertmacro OPEN_WITH_TYPES UN_OPEN_WITH

	DeleteRegKey HKCU "Software\Classes\${PRODUCT_NAME}"

	;DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\${PRODUCT_NAME}"
	;DeleteRegKey HKCU "Software\${PRODUCT_NAME}"

	!insertmacro UPDATEFILEASSOC
	
	; $INSTDIR is $LOCALAPPDATA\Diffractor, which is also where the app keeps the index database,
	; the settings file, the map tile cache and any dictionary the user downloaded. A recursive
	; delete of the whole folder therefore destroys the user's data along with the program, with no
	; prompt and no way back. Only what the installer wrote is removed, plus the app's own logs, and
	; the folders go only if they are empty afterwards.
	Delete /REBOOTOK "$INSTDIR\${PRODUCT32_EXE}"
	Delete /REBOOTOK "$INSTDIR\${PRODUCT64_EXE}"
	Delete "$INSTDIR\location-countries.txt"
	Delete "$INSTDIR\location-places.txt"
	Delete "$INSTDIR\location-states.txt"
	Delete "$INSTDIR\diffractor-tools.json"
	Delete "$INSTDIR\LICENSE.txt"
	Delete "$INSTDIR\COPYING.LGPLv3.txt"
	Delete "$INSTDIR\COPYING.GPLv3.txt"
	Delete "$INSTDIR\COPYING.LGPLv2.1.txt"
	Delete "$INSTDIR\LICENSE.libaom.txt"
	Delete "$INSTDIR\LICENSE.libtiff.txt"
	Delete "$INSTDIR\LICENSE.X3F.txt"
	Delete "$INSTDIR\PATENTS.libaom.txt"
	Delete "$INSTDIR\LICENSE.libfacedetection.txt"
	Delete "$INSTDIR\LICENSE.sface.txt"
	Delete "$INSTDIR\diffractor.log"
	Delete "$INSTDIR\diffractor.previous.log"
	Delete "$INSTDIR\languages\*.po"
	RMDir "$INSTDIR\languages"
	; Only the two shipped dictionary files: any other file here was downloaded by the user.
	Delete "$INSTDIR\dictionaries\en_US.aff"
	Delete "$INSTDIR\dictionaries\en_US.dic"
	RMDir "$INSTDIR\dictionaries"
	Delete $INSTDIR\uninstall.exe
	Delete "$STARTMENU\Programs\Diffractor.lnk"
	Delete "$DESKTOP\Diffractor.lnk"

	; Expected to fail while the user's data is still here, which is the point. /REBOOTOK must not be
	; used: this folder is not empty by design, and the flag would both schedule it for deletion on
	; reboot and end every uninstall on the "restart required" page.
	RMDir "$INSTDIR"

SectionEnd  
