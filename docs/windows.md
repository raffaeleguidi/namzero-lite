# namzero-lite su Windows

Stessa applicazione, stesso motore DSP, stessa web UI della versione Linux e
macOS. Cambiano i due pezzi che toccano il sistema operativo — **l'audio**
(WASAPI invece di ALSA/CoreAudio) e il **MIDI** (WinMM invece di
CoreMIDI/ALSA) — più il contorno: la finestra è **WebView2** invece di
WebKitGTK/WKWebView, e l'installazione è un `.exe` per-utente invece di un
pacchetto Debian o di un `.app`.

> **Stato (onesto).** Il pacchetto, il launcher e lo script dell'installer
> esistono e sono stati scritti; la sintassi Python è verificata, l'installer
> **non è mai stato compilato né eseguito su Windows**. Questo documento
> descrive come il pacchetto è fatto e come si costruisce; i punti ancora
> aperti sono in fondo, in [Cosa non è stato provato](#cosa-non-è-stato-provato).
> Vedi `WIN_PLAN.md` per il piano completo.

## Cosa c'è

- **Finestra nativa** con WebView2, via `pywebview`: non si apre il browser di
  sistema e chiudere la finestra chiude motore e web server.
- **Audio WASAPI** su un solo device full-duplex (XTONE e qualunque
  interfaccia USB class-compliant), in modalità **shared** nell'MVP.
- **MIDI WinMM** in ingresso e in uscita (footswitch, expression, LED del
  G-Board).
- **Config e dati nella tua profilo**, non accanto al programma: nessun
  permesso speciale, nessun `sudo`, nessun servizio.
- **Installazione per-utente** con disinstallatore, voce in *App e
  funzionalità*, scorciatoia nel menu Start e (opzionale) sul desktop.

Non c'è invece:

- **BLE MIDI**: fuori perimetro (fase 2). Su Windows non esiste un equivalente
  CoreMIDI per BLE, quindi il Chocolate non compare come sorgente. XTONE e
  G-Board sono USB MIDI e funzionano.
- Il pannello **WiFi**: su un laptop non c'è un access point da gestire. La
  web UI riconosce Windows come "desktop" e nasconde il tab.
- **Modalità exclusive/ASIO**, il pannello dell'XTONE, Windows ARM64, `winget`
  e MSIX.

## Installazione

1. Scarica `namzero-lite-<versione>-win64.exe` e avvialo. **Non serve
   l'amministratore**: l'installazione è per-utente e non scrive in
   `Program Files`, non tocca `HKLM`, non installa servizi.
2. Se Windows mostra **"Windows ha protetto il PC"** (SmartScreen) è perché
   l'installer **non è firmato** (la firma Authenticode è fuori perimetro):
   clicca *Ulteriori informazioni* e poi *Esegui comunque*. Il controllo che
   SmartScreen fa è "questo file è nuovo e non ha una reputazione": non è un
   antivirus che ha trovato qualcosa.
3. Scegli se vuoi la scorciatoia sul desktop, poi *Installa*.

Il programma finisce in `%LOCALAPPDATA%\Programs\namzero-lite` e si avvia dal
menu Start. Non c'è niente da configurare a mano: al primo avvio la finestra
compare subito e prepara da sola config e dati.

### Requisito: WebView2

Windows 11 e Windows 10 aggiornati hanno già il runtime **WebView2
Evergreen**. Se manca (Windows 10 vecchio, installazione "N" senza Edge), il
launcher mostra un messaggio con il link:
<https://developer.microsoft.com/microsoft-edge/webview2/>. Il motore e la UI
funzionerebbero lo stesso in un browser, ma la finestra dell'app non si apre.

## Primo avvio

Cosa succede, in ordine:

1. il launcher crea `%APPDATA%\namzero` e ci copia la configurazione di
   fabbrica (preset, `midi.json`, `tone3000.json`);
2. crea `%LOCALAPPDATA%\namzero` e ci copia i modelli `.nam` e le IR `.wav` di
   fabbrica — **solo se quelle cartelle sono vuote**, quindi un aggiornamento
   non sovrascrive quello che hai caricato;
3. collega `%LOCALAPPDATA%\namzero\config` a `%APPDATA%\namzero` con una
   giunzione NTFS (vedi sotto);
4. avvia il motore e il web server su `127.0.0.1:8080` e carica la UI nella
   finestra.

Se il motore non trova il device audio configurato, **non si chiude**: resta
in **modalità offline**, lo scrive nel log e la UI lo dice. Il device si sceglie
in *Impostazioni*; l'elenco dei device disponibili arriva dal motore
(`--list-audio-devices`), non da un comando di sistema.

### Perché una giunzione e non un symlink

Il motore apre `config/presets.json`, `models/…` e `irs/…` **relativi alla
propria working directory** (`src/main.cpp`). La cwd è
`%LOCALAPPDATA%\namzero`, ma la configurazione deve stare in `%APPDATA%\namzero`
(dati mobili) e i modelli in `%LOCALAPPDATA%` (dati locali). Il launcher
ricostruisce quindi il layout che il motore si aspetta:

```
%LOCALAPPDATA%\namzero\          cwd del motore
    config  -> %APPDATA%\namzero (giunzione NTFS)
    models\  irs\  state\
```

`Config` deve essere lo **stesso** file per motore e UI: se fossero due copie,
un preset salvato non comparirebbe nell'altra. Su Windows `os.symlink`
funziona solo con "Modalità sviluppatore" attiva o da amministratore, quindi
si usa `mklink /J` (giunzione), che non richiede privilegi.

## Dove stanno i file

| Cosa | Percorso |
|---|---|
| Programma (installer) | `%LOCALAPPDATA%\Programs\namzero-lite\` |
| Motore | `%LOCALAPPDATA%\Programs\namzero-lite\namzero-lite.exe` |
| Web UI | `%LOCALAPPDATA%\Programs\namzero-lite\web\` |
| Launcher (PyInstaller) | `%LOCALAPPDATA%\Programs\namzero-lite\python\` |
| Configurazione | `%APPDATA%\namzero\` (`presets.json`, `midi.json`, `tone3000.json`, `presets\`) |
| Modelli e IR tuoi | `%LOCALAPPDATA%\namzero\models`, `%LOCALAPPDATA%\namzero\irs` |
| Log (motore + web server + launcher) | `%LOCALAPPDATA%\namzero\state\namzero-lite-gui.log` |
| Lock del motore | `%TEMP%\namzero-lite.lock` |
| WebView (cookie TONE3000) | `%LOCALAPPDATA%\namzero\state\webview\` |

Un solo log: motore, web server e launcher scrivono nello stesso file, quindi
quando qualcosa non parte c'è un solo posto da guardare. La pagina d'errore
della finestra mostra le ultime righe e il comando per leggerle tutte.

## Audio

- Backend **WASAPI**, un device full-duplex per volta.
- Nell'MVP la modalità è **shared**: il mixer di Windows impone un periodo
  minimo di ~10 ms. Per un amplificatore è al limite, e va detto: la UI mostra
  il buffer reale, non un numero ottimistico. L'exclusive mode (64 frame)
  arriva solo se il POC lo promuove.
- I nomi dei device sono quelli di Windows (per esempio `Altoparlanti
  (Realtek(R) Audio)`, `XTONE`). Puoi scriverli così come sono: gli spazi sono
  ammessi.
- Non esistono `hw:`, `plughw:` né `aplay`: la UI chiede l'elenco al motore.
- `config/presets.json` installato ha `audio.device = "default"`, che è il
  primo candidato del fallback del motore. Non è un nome ALSA.

## MIDI

Su Windows il MIDI passa da **WinMM**: la G-Board e l'XTONE compaiono come
sorgenti MIDI USB, senza bridge.

Il punto che conta è **il nome**, come su macOS. Il file di fabbrica
`config/midi.json` nasce sul Raspberry e contiene nomi ALSA (`hw:XTONE`,
`hw:V106`): al primo avvio quei nomi non corrispondono a niente, e il motore lo
dice nel log elencando i nomi veri (`disponibili: "XTONE MIDI 1", "iCON
G_Boar"`). La corrispondenza è per sottostringa e senza distinzione di
maiuscole, quindi basta una parte del nome:

```json
{
  "devices": ["XTONE"],
  "gboard": { "device": "iCON G_Boar" }
}
```

Da modificare in `%APPDATA%\namzero\midi.json` (oppure dalla pagina
*Configurazione MIDI* della UI). Attenzione: `config/midi.json` contiene anche
`ble.socket` con un percorso POSIX (`/tmp/...`); su Windows il BLE è fuori
perimetro e quel campo non viene usato.

## Limiti da conoscere

- **Latenza**: in shared mode è quella che impone il mixer di Windows
  (~10 ms di periodo minimo, più il buffer). Non è la latenza di un amp
  analogico e non è ancora stata misurata con un cavo jack su Windows.
- **BLE MIDI assente**: il Chocolate non comparirà. Non è un guasto.
- **SmartScreen** a ogni nuova versione: l'installer non è firmato.
- **Nessun aggiornamento automatico**: si scarica il nuovo installer e si
  installa sopra. Config, modelli e IR restano dove sono.
- **Windows Firewall**: il web server ascolta solo su `127.0.0.1`, quindi
  Windows non chiede di aprire porte. (Su Linux serve `0.0.0.0` perché la UI
  può arrivare dal Raspberry; sul desktop no.)
- **Non c'è un `tail`**: per leggere il log,
  `powershell -NoProfile -Command "Get-Content -Tail 60 '%LOCALAPPDATA%\namzero\state\namzero-lite-gui.log'"`.

## Disinstallazione

*Impostazioni → App → App e funzionalità → namzero-lite → Disinstalla* (oppure
la voce nel menu Start). Non serve l'amministratore.

Il disinstallatore rimuove **il programma** e lascia **i tuoi dati**:

```
%APPDATA%\namzero        configurazione, preset salvati, token TONE3000
%LOCALAPPDATA%\namzero   modelli caricati, IR, log, cookie della finestra
```

All'inizio della disinstallazione viene chiesto *"Vuoi rimuovere anche la
configurazione e i dati utente?"*: il default è **No**. Rispondendo No, una
nuova installazione ritrova tutto com'era. Per rimuoverli a mano, cancella le
due cartelle.

## Pacchetto portabile (zip, senza installazione)

C'è un secondo formato, che **si costruisce interamente da macOS/Linux** e non
richiede una macchina Windows:

```bash
./scripts/build-win.sh          # motore Windows (se non c'e' gia')
./scripts/build-win-zip.sh      # -> dist/namzero-lite-<ver>-win64-portable.zip
```

Il motivo per cui esiste: l'installer ha bisogno di Inno Setup (solo Windows) e
di PyInstaller (non fa cross-compilazione), quindi non si può produrre da qui.
Il pacchetto portabile invece sì, perché il web server è stdlib pura e Python
embeddable è un archivio ufficiale di python.org.

Contenuto e comportamento:

| Voce | Note |
|---|---|
| `namzero-lite.exe` | il motore, già compilato |
| `web/`, `config/`, `models/`, `irs/` | UI, preset e materiale di fabbrica |
| `python/` | Python 3.11 embeddable (solo stdlib): serve a `web/server.py` |
| `namzero-lite.bat` | avvio: motore + web server + browser di sistema |
| `namzero-lite-portable.py` | il launcher (Job Object: chiudendo la console muoiono i figli) |

Differenze dall'installer, da sapere prima di usarlo:

- **niente finestra WebView2**: si apre il browser di sistema su
  `http://127.0.0.1:8080` (porta libera successiva se occupata). Il server
  ascolta **solo su 127.0.0.1**, quindi niente prompt del firewall di Windows;
- **tutto dentro la cartella**: config, preset, modelli, IR e `namzero-lite.log`
  restano lì, niente `%APPDATA%` né registro. Si copia su una chiavetta e
  riparte con quello che c'è dentro;
- **config adattata a Windows**: `audio.device = "default"` (l'endpoint WASAPI
  predefinito) e `midi.device = ""` (il motore prende il primo ingresso WinMM,
  perché i nomi ALSA come `hw:V106` non esistono su Windows);
- `./scripts/build-win-zip.sh --light` produce una variante senza modelli e IR
  (~5 MB invece di 18 MB).

Verificato da macOS: il pacchetto si costruisce, il Python embeddable parte
sotto Wine e serve `index.html` (200, ~78 KB), il motore degrada in modalità
offline senza traceback e il web server non va in errore quando `AF_UNIX` manca
(Wine). **Non** verificato: avvio su Windows vero, browser, audio, MIDI.

## Come si costruisce l'installer

Serve una macchina Windows x64 con:

- **Visual Studio 2022 Build Tools** (MSVC, `cl.exe`), CMake e Ninja;
- **Python 3.11 x64** con `pip install pyinstaller pywebview pythonnet`;
- **Inno Setup 6.3+** (`winget install JRSoftware.InnoSetup`): serve 6.3 per
  `ArchitecturesAllowed=x64compatible`.

Passi:

```powershell
# 1. motore (MSVC). Non lo fa build-installer.ps1: e' la fase F1 del piano.
cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-win                 # produce build-win\namzero-lite.exe

# 2. launcher + staging + installer
.\packaging\windows\build-installer.ps1
# output: dist\namzero-lite-<versione>-win64.exe
```

Il ciclo di build "da Linux/macOS" e' `scripts/build-win.sh` (mingw-w64 +
Wine), che scrive lo stesso `build-win\namzero-lite.exe`: `build-installer.ps1`
lo trova da solo. Su Windows la build che conta resta MSVC, per i motivi di
`WIN_PLAN.md` (sezione 11): mingw non sostituisce MSVC, lo affianca.

Opzioni utili:

```powershell
.\packaging\windows\build-installer.ps1 -SkipAssets   # build light: senza modelli/IR (~10 MB)
.\packaging\windows\build-installer.ps1 -Version 0.2.1
.\packaging\windows\build-installer.ps1 -SkipLauncher # riusa dist\win\app\python (iterazione)
.\packaging\windows\build-installer.ps1 -Clean
.\packaging\windows\build-installer.ps1 -EnginePath D:\build\namzero-lite.exe -IsccPath "C:\Program Files (x86)\Inno Setup 6\ISCC.exe"
```

Lo script prepara `dist\win\app` con il layout che l'installer copia in
`%LOCALAPPDATA%\Programs\namzero-lite`, poi chiama `ISCC`. Se il motore non
c'è, si ferma e lo dice, invece di produrre un installer che non suona.

### Cosa assume l'installer, e da dove viene

| Percorso nello staging | Da dove viene | Chi lo usa |
|---|---|---|
| `app\namzero-lite.exe` | build MSVC (`CMakeLists.txt`, target `namzero-lite`) | il launcher, come `ENGINE` |
| `app\web\` | `web/` del repo | web server, `NAMZERO_ROOT` per i dati |
| `app\python\namzero-lite-win.exe` | PyInstaller one-folder di `packaging/windows/namzero-lite-win.py` | la scorciatoia |
| `app\python\_internal\namzero-lite-gui.py` | `--add-data` da `packaging/launcher/` | importato dal launcher Windows |
| `app\config\` | `config/` del repo, con `audio.device` riscritto a `default` | copiato in `%APPDATA%\namzero` al primo avvio |
| `app\models\*.nam` | `models/` del repo | copiato in `%LOCALAPPDATA%\namzero\models` |
| `app\irs-factory\*.wav` | `irs/*.wav` del repo | copiato in `%LOCALAPPDATA%\namzero\irs` |
| `app\VERSION` | `VERSION` del repo | titolo della finestra |

I nomi non sono inventati: `config/`, `models/` e `irs/` sono quelli che il
motore apre relativamente alla cwd (`src/main.cpp`), e `irs-factory/` è il nome
che il launcher usa per le IR di fabbrica (le stesse scelte di
`scripts/build-mac.sh`).

## Cosa è stato provato

Scritto e verificato **da macOS**, con due giri distinti.

**Motore (cross-compilato e fatto girare sotto Wine, 2026-12-09)**

- mingw-w64 compila tutto il motore, core NAM compreso: `build-win/namzero-lite.exe`
  è un `PE32+ x86-64`. Zero warning con `-Wall -Wextra -Wpedantic` sulle unità
  nuove.
- `ctest` in Wine: **14/14** (wah_autoengage, drive_klon, switch_debounce,
  mod_fx, slot_params, wah_tone, filter, eq, looper_slot, convolver_latency,
  meter, tuner, midi_parser, midi_config). Esclusi perché POSIX:
  `midi_socket`, `midi_api`, `nam_api`.
- `--print-config` su un preset del repo arriva in fondo (slot amp compreso);
  con un preset nel formato `params` legge i set per variante giusti
  (`mod.rate_hz`, `drive.amount` della variante attiva).
- Senza device audio degrada in offline con un messaggio chiaro, non esce e
  non va in crash loop.
- macOS resta intatto: `ctest` **19/19**, `verify_presets.py` 13/13.

**Packaging**

- verificato: sintassi Python (`py_compile`) dei tre file, import del launcher
  condiviso e del front-end Windows fuori da Windows, ramo POSIX (percorsi
  XDG, link di `config`, seeding) identico a prima, test delle API web
  (52 + 23 controlli) verdi.

**Non verificato** (serve Windows vero): compilazione **MSVC** (il workflow
`windows.yml` è scritto ma non è mai girato), apertura dell'XTONE via WASAPI,
formati e latenza reali, jitter e xrun, MIDI WinMM e LED della G-Board,
PyInstaller con pywebview/WebView2, apertura della finestra, socket di
controllo su Windows (Wine 8 non ha AF_UNIX: si è visto solo il percorso
d'errore), re-exec al cambio preset, **installazione e disinstallazione** su
una macchina pulita, percorsi con spazi, SmartScreen.

Regola che ne discende, la stessa del piano: finché qualcuno non l'ha
**suonata** su Windows, la fase audio non è chiusa. "Compila" e "i test
passano" non sono la stessa cosa di "si sente".

## Dove sta il codice

| Pezzo | File |
|---|---|
| Backend audio WASAPI (shared, render+capture) | `src/audio/wasapi_io.{h,cpp}` |
| Anello frame condiviso dai backend | `src/audio/frame_ring.h` |
| MIDI WinMM in/out | `src/control/winmm_midi.{h,cpp}` |
| Shim POSIX (lock, re-exec, console, socket) | `src/main.cpp`, `src/control/socket_util.h` |
| Ramo build e toolchain | `CMakeLists.txt`, `docker/win-toolchain.cmake` |
| Ciclo veloce mingw + Wine | `scripts/build-win.sh`, `docker/Dockerfile.win-cross` |
| Probe WASAPI (POC-1) | `poc/wasapi_probe.cpp` |
| CI MSVC | `.github/workflows/windows.yml` |
| Launcher e installer | `packaging/windows/` |

### Nota sul piano

`WIN_PLAN.md` §F2 dice "due `IAudioClient` sullo stesso `IMMDevice`": non è
così che funziona WASAPI, perché gli endpoint sono per direzione (un endpoint
di render non cattura). L'implementazione usa l'endpoint di render e il suo
corrispondente di capture dello stesso device fisico, con un'euristica sul
nome ("Speakers (XTONE)" ↔ "Microphone (XTONE)") e, in mancanza, l'unico
endpoint di capture disponibile. Driver esotici possono richiedere il nome
device scritto a mano.
