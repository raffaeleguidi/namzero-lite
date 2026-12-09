; namzero-lite - installer Windows x64 (Inno Setup 6)
;
; Installazione PER-UTENTE, senza amministratore:
;   %LOCALAPPDATA%\Programs\namzero-lite\    programma (questo installer)
;   %APPDATA%\namzero\                       config utente (creata al 1o avvio)
;   %LOCALAPPDATA%\namzero\                  dati utente: modelli, IR, log
;
; Nessuna scrittura in Program Files, nessuna chiave HKLM, nessun servizio:
; non serve UAC e non serve una firma per installare (la firma Authenticode
; serve solo a non vedere SmartScreen, ed e' fuori perimetro).
;
; COME SI COMPILA
;   .\packaging\windows\build-installer.ps1
; che prepara dist\win\app e chiama ISCC con /DMyAppVersion=<VERSION>.
; A mano, dalla GUI di Inno Setup, funziona lo stesso purche' dist\win\app
; esista: la versione mostrata sara' quella di fallback qui sotto.
;
; PARAMETRI /D (definibili da riga di comando)
;   /DMyAppVersion=0.2.1     versione (default: 0.0.0, solo per prove)
;   /DSkipAssets=1           build "light": NON include models\ e irs-factory\
;                            (~10 MB invece di ~25 MB); l'app parte e la UI
;                            resta usabile, ma i preset di fabbrica non
;                            trovano modelli e IR finche' non ne carichi uno.
;   /DMyIcon=<percorso.ico>  icona dell'installer (opzionale)

#ifndef MyAppVersion
  #define MyAppVersion "0.0.0"
#endif

; Radice dello staging preparata da build-installer.ps1: contiene esattamente
; il layout che finisce in {app} (vedi docs\windows.md).
#define AppRoot "..\..\dist\win\app"

; Icona dell'installer: la passa build-installer.ps1 con /DMyIcon=<percorso>.
; Senza, Inno usa l'icona predefinita: non e' un errore, solo meno bella.

[Setup]
; AppId stabile: e' la chiave della voce in App e funzionalita'. Non va
; cambiato fra versioni, altrimenti un aggiornamento installa una seconda copia.
AppId={{8D4A30C1-E4F5-4962-BA82-DF586534DC19}
AppName=namzero-lite
AppVersion={#MyAppVersion}
AppVerName=namzero-lite {#MyAppVersion}
AppPublisher=namzero-lite
VersionInfoVersion={#MyAppVersion}

; --- per-utente, senza UAC ---
DefaultDirName={localappdata}\Programs\namzero-lite
; Il dialog "installa per tutti / solo per me" non ha senso qui: non c'e' una
; modalita' per-macchina. Lasciandolo vuoto, /ALLUSERS non e' accettato.
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=
DefaultGroupName=namzero-lite
DisableProgramGroupPage=yes
AllowNoIcons=yes

; --- piattaforma ---
; x64compatible include Windows 11 ARM64 (esegue l'x64 in emulazione).
; Serve Inno Setup 6.3 o successivo per questa parola chiave.
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; Windows 10 1809 e' il minimo del piano (WIN_PLAN.md, sezione 3): prima non c'e'
; AF_UNIX e WebView2 non e' stabile.
MinVersion=10.0.17763

; --- output ---
OutputDir=..\..\dist
OutputBaseFilename=namzero-lite-{#MyAppVersion}-win64
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
WizardSizePercent=110
#ifdef MyIcon
SetupIconFile={#MyIcon}
#endif

; --- disinstallazione ---
UninstallDisplayName=namzero-lite
UninstallDisplayIcon={app}\python\namzero-lite-win.exe
; I file dell'app sono in uso solo mentre l'app gira: Inno li chiude con
; Restart Manager invece di far fallire la disinstallazione.
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "italian"; MessagesFile: "compiler:Languages\Italian.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
; --- motore (eseguibile separato, compilato da CMake) ---
Source: "{#AppRoot}\namzero-lite.exe"; DestDir: "{app}"; Flags: ignoreversion

; --- web UI: gli stessi file del pacchetto Debian ---
Source: "{#AppRoot}\web\*"; DestDir: "{app}\web"; Flags: ignoreversion recursesubdirs createallsubdirs; Excludes: "__pycache__\*,*.pyc,*.pyo"

; --- launcher PyInstaller one-folder (namzero-lite-win.exe + _internal) ---
Source: "{#AppRoot}\python\*"; DestDir: "{app}\python"; Flags: ignoreversion recursesubdirs createallsubdirs

; --- factory della config: il launcher la copia in %APPDATA%\namzero al 1o avvio ---
Source: "{#AppRoot}\config\*"; DestDir: "{app}\config"; Flags: ignoreversion recursesubdirs createallsubdirs

; --- versione, letta dal launcher per il titolo della finestra ---
Source: "{#AppRoot}\VERSION"; DestDir: "{app}"; Flags: ignoreversion

; --- modelli e IR di fabbrica (esclusi con /DSkipAssets=1) ---
; Il launcher li copia in %LOCALAPPDATA%\namzero\{models,irs} solo se quelle
; directory sono vuote: un aggiornamento non sovrascrive quello che hai caricato.
#ifndef SkipAssets
Source: "{#AppRoot}\models\*.nam"; DestDir: "{app}\models"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#AppRoot}\irs-factory\*.wav"; DestDir: "{app}\irs-factory"; Flags: ignoreversion skipifsourcedoesntexist
#endif

[Icons]
Name: "{group}\namzero-lite"; Filename: "{app}\python\namzero-lite-win.exe"; WorkingDir: "{app}"; IconFilename: "{app}\python\namzero-lite-win.exe"
Name: "{group}\{cm:UninstallProgram,namzero-lite}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\namzero-lite"; Filename: "{app}\python\namzero-lite-win.exe"; WorkingDir: "{app}"; IconFilename: "{app}\python\namzero-lite-win.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\python\namzero-lite-win.exe"; Description: "{cm:LaunchProgram,namzero-lite}"; WorkingDir: "{app}"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; PyInstaller e la web UI cambiano file fra una versione e l'altra: si
; rimuovono per intero, cosi' un aggiornamento non lascia moduli vecchi che
; verrebbero caricati al posto dei nuovi.
Type: filesandordirs; Name: "{app}\python"
Type: filesandordirs; Name: "{app}\web"
Type: dirifempty; Name: "{app}"

; %APPDATA%\namzero e %LOCALAPPDATA%\namzero NON sono elencati qui di
; proposito: la disinstallazione non tocca i dati dell'utente. Chi vuole
; rimuoverli risponde Si' alla domanda di InitializeUninstall (sotto) oppure
; cancella le due cartelle a mano.

[Messages]
; Testo finale: e' l'unico posto in cui si spiega cosa succede al primo avvio.
; SmartScreen compare PRIMA (all'apertura dell'installer), ma ripeterlo qui
; costa una riga e evita la segnalazione "l'app non parte".
FinishedLabel=namzero-lite e' installato.%n%nAvvialo dal menu Start (o dalla scorciatoia sul desktop). Al primo avvio la finestra compare subito e prepara la configurazione in %%APPDATA%%\namzero e i dati in %%LOCALAPPDATA%%\namzero: puo' richiedere qualche secondo.%n%nSe il motore non trova un device audio resta in modalita' offline e lo dice nella UI: il device si sceglie in Impostazioni.%n%nNota: se Windows ha mostrato "Windows ha protetto il PC" all'apertura di questo installer, e' perche' il programma non e' firmato (SmartScreen). Si prosegue con "Ulteriori informazioni" e poi "Esegui comunque". L'installazione e' per-utente: nessun amministratore, nessun servizio.

[Code]
{ La disinstallazione lascia i dati: la domanda e' l'equivalente della casella
  "rimuovi anche i dati utente" di altri installer, e il default e' No. }
function InitializeUninstall(): Boolean;
var
  Answer: Integer;
  ConfigDir, DataDir: String;
begin
  Result := True;
  ConfigDir := ExpandConstant('{userappdata}\namzero');
  DataDir := ExpandConstant('{localappdata}\namzero');
  Answer := MsgBox(
    'Vuoi rimuovere anche la configurazione e i dati utente?' + #13#10 + #13#10 +
    ConfigDir + '  (configurazione)' + #13#10 +
    DataDir + '  (modelli, IR, log)' + #13#10 + #13#10 +
    'Scegli No per conservarli: una nuova installazione li ritrova.',
    mbConfirmation, MB_YESNO or MB_DEFBUTTON2);
  if Answer = IDYES then
  begin
    DelTree(ConfigDir, True, True, True);
    DelTree(DataDir, True, True, True);
  end;
end;
