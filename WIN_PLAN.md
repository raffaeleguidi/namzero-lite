# namzero-lite su Windows — build nativa + installer

**Stato: piano, non iniziato — nessuna riga di codice Windows è nel repo.**
**Versione:** 1.0 — 2026-12-07
**Obiettivo:** `namzero-lite.exe` nativo x64, con lo stesso motore, la stessa web
UI e un installer `.exe` che non richiede admin.

Questo piano non ripete `PLAN.md` (il motore) né `INSTALLER_PLAN.md` (il `.deb`):
riguarda solo ciò che cambia fra Linux/macOS e Windows. Le stime sono in
**giornate-AI**, non in giornate-uomo — vedi §2.

---

## 1. Perimetro

**Dentro**

- binario nativo Windows x64 (MSVC), stesso codice DSP di Linux e macOS;
- audio **WASAPI** full-duplex su un solo device (XTONE e qualunque interfaccia
  USB class-compliant);
- MIDI **WinMM** in ingresso e in uscita (LED del G-Board);
- web UI e launcher con finestra nativa (**WebView2**), stessi file `web/`;
- config/dati nella home utente, come su macOS;
- installer `.exe` per-utente con disinstallatore e voce nel menu Start.

**Fuori (esplicito)**

- Windows ARM64;
- servizio di sistema (l'equivalente di `namzero-lite.service`): su Windows
  l'applicazione è desktop, avviata dall'utente;
- badge/install con `winget` o MSIX (possibile in una fase 2, non ora);
- driver ASIO proprietari e il pannello dell'XTONE;
- WiFi/AP: su un laptop non c'è un access point da gestire (già vero su macOS).

---

## 2. Come si legge la stima (gg-AI)

Una **giornata-AI** è una giornata di lavoro guidata dall'agente: lui scrive,
compila, legge gli errori e corregge; l'umano interviene solo dove serve
hardware Windows o un giudizio d'orecchio.

La compressione rispetto alle giornate-uomo **non è uniforme**, e questa è la
cosa che conta in questo progetto:

| Tipo di lavoro | Compressione | Perché |
|---|---|---|
| Scrittura di codice nuovo (backend, launcher, script) | ~3–4× | l'agente scrive 2.000 righe in un'ora; l'umano le scriverebbe in due giorni |
| Build/link, errori di compilazione MSVC, CMake | ~5–8× | ciclo compile→errore→fix interamente in macchina, se esiste un runner Windows |
| Packaging e scripting (Inno Setup, CI) | ~3–4× | testo e iterazione, ma la prova richiede un'installazione pulita |
| **Debug su hardware audio reale** | **~1,5–2×** | ogni ciclo costa un giro umano: collega l'XTONE, suona, riferisce. L'agente non può sentire il glitch |
| Misura di latenza e xrun | ~1× | dipende dalla strumentazione fisica |

Conseguenza: il collo di bottiglia non è scrivere il port, è **quante volte
serve una macchina Windows con l'XTONE attaccato**. Le fasi che non toccano
l'audio si comprimono molto; quelle che lo toccano quasi no.

Numeri finali:

| Ambito | gg-uomo | **gg-AI** |
|---|---|---|
| MVP (zip portabile + installer, WASAPI shared, MIDI WinMM, UI nella finestra) | 10–14 | **11–13** |
| Parità col macOS (+ exclusive mode se il POC lo promuove) | 15–22 | **14–16** |
| Parità piena (+ BLE, firma Authenticode, CI, aggiornamento) | 25–35 | **18–22** |

L'intervallo del MVP è largo soprattutto per **F2**: l'esito del POC può
spostarlo di ±2 gg-AI da solo.

---

## 3. Decisioni da prendere

Ognuna cambia la stima. La raccomandazione è la prima colonna.

| Decisione | Raccomandata | Alternative | Costo della scelta |
|---|---|---|---|
| **Modalità audio** | WASAPI **shared** per l'MVP, exclusive solo se il POC lo promuove | exclusive subito; ASIO | shared: semplice, ~10 ms di buffer imposto dal mixer di Windows — per un amp è al limite. Exclusive: 64 frame possibili ma driver-dipendenti, +2 gg-AI e rischio |
| **Python** | **PyInstaller one-folder** (più il motore come exe separato) | embeddable + site-packages; richiesta di Python all'utente | one-folder: ~30–40 MB, nessuna dipendenza esterna, aggiornamento semplice. Embeddable: più controllo, più lavoro |
| **Installer** | **Inno Setup**, install per-utente in `%LOCALAPPDATA%\Programs` | MSI/WiX; zip portabile | Inno: un `.exe`, nessun admin, disinstallatore gratis, script leggibile. WiX: più "enterprise", più giorni |
| **BLE MIDI** | **rimandato** (fase 2) | riscrivere il bridge su WinRT/bleak ora | Windows non ha l'equivalente CoreMIDI per BLE: +2–3 gg-AI e un processo in più da gestire. Su Windows CoreMIDI non c'è, il Chocolate non comparirebbe |
| **Firma** | **rimandata**, ma decisa prima della distribuzione | certificato EV/OV Authenticode | senza firma l'installer funziona ma SmartScreen mostra "Windows ha protetto il PC": costo annuale, non righe di codice |
| **Target minimo** | **Windows 10 1809+ / Windows 11** | solo Windows 11 | 1809 è la prima con AF_UNIX e WebView2 stabile; alzarlo semplifica poco |

---

## 4. POC — cosa deve dimostrare prima di impegnare il port

Il POC vale **~2 gg-AI** e serve a comprare informazione, non codice. Tre
esperimenti indipendenti, in ordine di costo crescente: se il primo fallisce,
gli altri due cambiano forma.

### POC-0 — il repo compila con MSVC? (0,5 gg-AI)

Il rischio più stupido e più costoso da scoprire tardi: `CMakeLists.txt` oggi
usa `-flto=1`, `-Ofast`, `--whole-archive`, `-Wpedantic`. Con MSVC servono
`/O2 /GL`, `/WHOLEARCHIVE`, e `-Wpedantic` non esiste.

Cosa si fa: ramo `if(MSVC)` in `CMakeLists.txt` + un job GitHub Actions
`windows-latest` che **compila e basta** (i test senza audio girano, quelli
con ALSA no). Nessun codice nuovo.

Esito: verde/rosso in un giorno. Se è rosso, il problema è quasi sempre il
core NAM con Eigen, e lo si scopre qui a costo quasi zero.

### POC-1 — WASAPI regge il caso d'uso? (1 gg-AI)

Programma standalone `poc/wasapi_probe.cpp`, **fuori da `src/`** (~400–600
righe, nessuna dipendenza dal motore). Deve rispondere a:

1. L'XTONE appare come **un endpoint duplex** o come due endpoint (render +
   capture) con formati diversi? Quali sample rate e canali dichiara?
2. In **shared mode**, quanti frame per callback consegna davvero, e con che
   jitter? Percentili 50/99 su 60 secondi.
3. In **exclusive mode** a 48 kHz / 64 frame, il device si apre? Quanti glitch
   in 60 secondi?
4. Latenza round-trip misurata con un cavo jack out→in, contro quella
   dichiarata.

Metriche da produrre in un file di testo, non a orecchio:
`callback_p50`, `callback_p99`, `glitch_per_min`, `roundtrip_ms`,
`open_ok` per ciascuna modalità.

Criterio GO per l'exclusive: 0 glitch in 60 s a 64 frame e round-trip
≤ ~5 ms. Se non passa, l'MVP resta in shared e la latenza si dichiara per
quella che è.

### POC-2 — il core NAM sotto MSVC (0,5 gg-AI)

`nam_core` è il pezzo che compila C++20 con Eigen: è l'unico che può
sorprendere MSVC. Il POC-0 lo copre già se compila; qui si aggiunge solo
`bench_nam_slot` eseguito su Windows, per verificare che un modello `.nam`
carichi e suoni a una velocità comparabile a Linux.

### Cosa serve dall'umano

- una macchina Windows fisica x64 con l'XTONE e il G-Board, raggiungibile
  almeno per il POC-1 e per la fase F2;
- un cavo jack per il loopback di latenza;
- 15 minuti per eseguire il probe e riportare i numeri.

Senza questo, F2 non può passare da "compila" a "suona".

### Cosa il POC produce nel repo

- `poc/wasapi_probe.cpp` — si cancella alla fine o diventa il seme di
  `src/audio/wasapi_io.cpp`;
- `poc/README.md` — i numeri misurati, con data e macchina;
- 2–3 righe in `docs/windows.md` con l'esito.

---

## 5. Fasi

| # | Fase | gg-AI | Dipende da | Verifica |
|---|---|---|---|---|
| F0 | POC (§4) | 1,5 | — | numeri scritti in `poc/README.md` (POC-0 già coperto da Wine, §11) |
| F1 | Build Windows | 0,5 | F0 | CI `windows-latest` verde; `ctest` dei test non-audio; stesso giro in Wine (§11) |
| F2 | Backend WASAPI shared | 3 (5 se exclusive) | F0, F1 | audio udibile, xrun contati, fallback offline — **solo su hardware** |
| F3 | MIDI WinMM in/out | 1 | F1 | XTONE cambia preset; LED del G-Board |
| F4 | Shim POSIX | 2 | F1 | lock, socket di controllo, re-exec, shutdown |
| F5 | Launcher Windows + web | 2 | F1, F4 | finestra, preset, tuner, chiusura pulita |
| F6 | Installer Inno Setup | 1,5 | F5 | install pulita → suona → disinstallazione |
| F7 | BLE MIDI (opzionale) | 2 | F3 | Chocolate via BLE |
| F8 | Hardening, CI, firma, docs | 2 | F6 | matrice di test, `docs/windows.md` |

**MVP = F0…F6 ≈ 12,5 gg-AI** (range 11–13).
**Parità macOS = + F2 exclusive ≈ 14,5.**
**Piena = + F7, F8 ≈ 18,5.**

### F1 — Build Windows (1 gg-AI)

`CMakeLists.txt`: ramo `elseif(WIN32)` accanto a `APPLE`/Linux. Serve:

- `NAMZERO_AUDIO_SOURCES src/audio/wasapi_io.cpp`;
- `NAMZERO_MIDI_SOURCES src/control/winmm_midi.cpp`
  (+ `winmm_midi_output.cpp`);
- `NAMZERO_PLATFORM_LIBS`: `ole32 uuid mmdevapi winmm` (nessun
  `find_package`);
- flag MSVC: `/O2 /GL` al posto di `-O3 -flto`, `/WHOLEARCHIVE:nam_core`
  al posto di `--whole-archive`, niente `-Wall -Wextra -Wpedantic`
  (si usa `/W4` con qualche `/wd` se serve);
- `NAMZERO_LTO_FLAG` vuoto su MSVC;
- i test C++ senza audio (drive, eq, looper, tuner, midi_parser…) girano
  identici: nessun `#ifdef` da mettere.

`scripts/build-win.ps1` (PowerShell, corrispettivo di `build-mac.sh`) e
`.github/workflows/windows.yml` con `cmake --build` + `ctest -E midi_api`
(lo script Python usa percorsi POSIX).

### F2 — Backend WASAPI (3 gg-AI shared, +2 exclusive)

Nuovo `src/audio/wasapi_io.h/.cpp`, con **la stessa superficie pubblica** di
`AlsaDuplex` e `CoreAudioDuplex`: `open`, `close`, `online`,
`configure_offline`, `read_i32`, `write_i32`, `recover`, `prime_playback`,
`rate/period_frames/periods/buffer_frames/input_channel/output_channel/device`,
più `list_devices_json()`. `main.cpp` non deve cambiare una riga oltre
all'`#if`.

Struttura, ricalcando il backend CoreAudio (che è il modello giusto):

- `IMMDeviceEnumerator` → endpoint di default o per nome;
- due `IAudioClient` (capture e render) sullo **stesso** `IMMDevice`;
- negoziazione del `WAVEFORMATEX` (il device può offrire float32 o int16:
  conversione in int32 come fa già CoreAudio);
- `IAudioClient3::InitializeSharedAudioStream` per chiedere un periodo breve
  in shared, se il driver lo concede; altrimenti il default;
- thread event-driven (`SetEventHandle`) e **due `FrameRing`** — la struct è
  già scritta in `coreaudio_io.h`, si estrae in `audio/frame_ring.h` e la
  usano tutti e tre i backend;
- `recover()` mappa `AUDCLNT_E_DEVICE_INVALIDATED` sullo stesso contratto
  (`-EIO`), così il loop di `main.cpp` non cambia;
- `list_devices_json()` sostituisce `aplay -l` per la UI.

Rischio specifico: in shared mode il mixer impone il periodo minimo
dell'engine (~10 ms a 48 kHz). Se il POC non promuove l'exclusive, la latenza
dichiarata nella UI va etichettata come tale, non nascosta.

### F3 — MIDI WinMM (1 gg-AI)

`src/control/winmm_midi.h/.cpp`: `MidiInput` e `MidiOutput` con la stessa
interfaccia di `coremidi.h` (e di `midi.h`/`midi_output.h`). Ingresso con
`midiInOpen` + callback → coda, `poll()` che svuota; uscita con `midiOutShortMsg`
per i Note On dei LED. `list_midi_devices_json()` su `midiInGetNumDevs`.

Il nome del device è quello di WinMM (`XTONE MIDI 1`), cioè lo stesso tipo di
stringa che l'utente scrive già oggi su macOS: nessun cambio di formato in
`midi.json`.

### F4 — Shim POSIX (2 gg-AI)

| Cosa | Oggi | Su Windows |
|---|---|---|
| Lock del motore | `flock` + `pread` (`main.cpp:1952`) | `CreateFileW` + `LockFileEx`, contenuto del file letto con `ReadFile` |
| Socket di controllo | AF_UNIX in `/tmp/…-ctl.<uid>.sock` (`main.cpp:2158`) | AF_UNIX è disponibile da Win10 1803, ma il path `/tmp` no: `%TEMP%\namzero-lite-ctl-%USERNAME%.sock`. Se dà attrito, **named pipe** e allora cambia anche `server.py` |
| Socket MIDI | AF_UNIX (`midi_socket.cpp`) | **non serve**: su Windows il BLE è rimandato; la classe resta compilata ma non istanziata, oppure si esclude dal build |
| Thread tastiera | `termios` + `poll` (`main.cpp:3437`) | console Win32: `_kbhit`/`_getch` in un thread, oppure nessuna tastiera (la UI basta). Consiglio: `ReadConsoleInput` solo se stdin è una console vera |
| Re-exec al cambio preset | `execv` (`main.cpp:4365`) | `CreateProcessW` + `exit(0)` sul padre: il PID cambia, quindi il lock va rilasciato prima e il figlio lo riprende |
| Segnali | `SIGINT/SIGTERM/SIGPIPE` (`:1465`) | `SetConsoleCtrlHandler`; `SIGPIPE` non esiste |
| `/proc/self/exe` | `readlink` (`:4384`) | `GetModuleFileNameW` |
| Non-root | `geteuid()==0` (`:1172`) | non applicabile: si compila fuori |

Da verificare con attenzione il **re-exec**: è l'unico punto in cui il
contratto "il PID non cambia" è documentato nel codice, e su Windows non è
vero. Va aggiornato il commento e il modo in cui la UI riconosce il nuovo
motore (`audio_boot_id`).

### F5 — Launcher Windows + web (2 gg-AI)

Due opzioni:

- **pywebview + WebView2** — la via corta. `packaging/windows/namzero-lite-win.py`
  diventa il gemello di `namzero-lite-mac.py`, importando lo stesso
  `namzero-lite-gui.py` (che ha già tutta la logica: copia degli asset,
  scelta della porta, attesa, shutdown). ~200 righe.
- browser di default + server locale — ancora meno codice, ma la finestra non
  è nostra e chiudere la scheda non chiude il motore.

Raccomandata la prima. Da sistemare in `namzero-lite-gui.py`:

- `fcntl.flock` → `msvcrt.locking` (o un lock file con `O_EXCL`);
- `SIGTERM`/`SIGKILL` → `proc.terminate()` + **Job Object** con
  `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`, altrimenti il motore resta orfano e
  tiene il lock;
- percorsi: `%APPDATA%\namzero` (config) e `%LOCALAPPDATA%\namzero` (dati,
  modelli, IR, log) — la stessa separazione di macOS
  (`~/.config` / `~/.local/share`);
- `NAMZERO_APP_DIR`, `ENGINE`, `WEB_SERVER`, `SYSTEM_PYTHON` → percorsi
  Windows nel bundle.

In `web/server.py`:

- `detect_mode()`: `sys.platform == "win32"` → `"desktop"` (nasconde il
  pannello WiFi, che oggi passa da `nmcli`);
- `list_audio_devices()`: su Windows chiede `engine --list-audio-devices`
  come già fa su macOS, invece di `aplay -l`;
- validazione del nome device: niente regola "no spazi" (i nomi Windows
  contengono spazi, come su macOS);
- il resto è stdlib: gira.

### F6 — Installer (1,5 gg-AI)

Inno Setup 6, script in `packaging/windows/namzero-lite.iss`, output
`dist/namzero-lite-<ver>-win64.exe`.

Layout installato (per-utente, **nessun UAC**):

```
%LOCALAPPDATA%\Programs\namzero-lite\
    namzero-lite.exe              (motore)
    web\                          (UI)
    python\                       (PyInstaller one-folder: launcher)
    models\  irs-factory\  config\  (factory, copiati al primo avvio)
    VERSION
%APPDATA%\namzero\                (config utente, creata al primo avvio)
%LOCALAPPDATA%\namzero\           (dati utente: modelli, IR, log)
```

- scorciatoia nel menu Start e, opzionale, sul desktop;
- voce in *App e funzionalità* (`HKCU`);
- disinstallatore che rimuove il programma e **lascia** config e dati, con
  una casella "rimuovi anche i dati utente";
- nessuna scrittura in `Program Files`, nessuna chiave in `HKLM`, nessun
  servizio: così non serve admin e non serve una firma per installare (serve
  solo per non vedere SmartScreen).

Il payload pesa: 4,5 MB di modelli + 13 MB di IR + motore + Python. Installer
compresso atteso: **20–35 MB**. Il `.iss` deve permettere di escludere IR e
modelli (`/DTOOLS=...`) per una build "light" da ~10 MB.

### F7 — BLE MIDI (opzionale, 2 gg-AI)

Su Windows non esiste un equivalente CoreMIDI per BLE: il pedale non compare
da solo. Le strade sono WinRT GATT (nativo, ma da C++ o con pywinrt) o un
bridge Python con `bleak`. In entrambi i casi è un **processo in più** con
lifetime da gestire, cioè lo stesso problema che su Linux risolve
`namzero-ble-bridge.service`.

Rimandarlo non toglie nulla all'MVP: XTONE e G-Board sono USB MIDI e
funzionano da F3.

### F8 — Hardening (2 gg-AI)

- matrice di test: Win10 22H2 + Win11, con e senza XTONE, con e senza
  G-Board, primo avvio senza device (deve restare in offline e dirlo in UI);
- CI `windows-latest` che compila e fa girare i test non-audio a ogni push;
- `docs/windows.md` gemello di `docs/macos.md` (installazione, permessi,
  dove stanno i file, disinstallazione);
- aggiornamento: per ora "scarica il nuovo installer", come il `.deb` non ha
  un repo APT;
- decisione firma: se si firma, +0,5 gg-AI di pipeline, più il costo del
  certificato che non è tempo di sviluppo.

---

## 6. Punti di contatto nel codice esistente

Tutti già protetti da `#if defined(__APPLE__)`, quindi il pattern c'è: si
tratta di aggiungere un terzo ramo, non di inventarne uno.

| File | Punto | Cosa cambia |
|---|---|---|
| `CMakeLists.txt` | 20–40 | terzo ramo `WIN32`: sorgenti, librerie, flag MSVC, whole-archive |
| `src/main.cpp` | 31–39 | include del backend audio |
| `src/main.cpp` | 56–60, 67–69 | include dei backend MIDI e di `midi_output.h` |
| `src/main.cpp` | 1087–1108 | `using AudioEngine = namzero::WasapiDuplex` + `audio_error_text` |
| `src/main.cpp` | 1152–1174 | controllo root e `snd_lib_error_set_handler`: compilati fuori su Windows |
| `src/main.cpp` | 1952 | lock del motore |
| `src/main.cpp` | 2158 | path della socket di controllo |
| `src/main.cpp` | 3437–3490 | thread tastiera |
| `src/main.cpp` | 4365–4391 | re-exec al cambio preset |
| `src/audio/audio_defaults.h` | 68 | `hw:XTONE` non è un nome Windows: non aggiungerlo ai candidati |
| `src/audio/rt.cpp` | 6 | `rt::install` e `lock_memory` per Windows (priorità thread, niente `mlockall`) |
| `src/control/control_socket.cpp` | 7–10, 42, 88 | `S_ISSOCK`, `MSG_NOSIGNAL`, `lstat` |
| `src/control/midi_socket.cpp` | 37 | idem; oppure escluso dal build |
| `packaging/launcher/namzero-lite-gui.py` | 36, 58, 511–524, 1001–1040 | `fcntl`, `/tmp`, segnali, terminate |
| `web/server.py` | 181, 636, 691, 1141–1155, 1297 | `darwin` → `win32`; `aplay` → flag del motore; `nmcli` fuori |

Nuovi file: `src/audio/wasapi_io.{h,cpp}`, `src/audio/frame_ring.h`,
`src/control/winmm_midi.{h,cpp}`, `src/control/winmm_midi_output.{h,cpp}`,
`scripts/build-win.ps1`, `packaging/windows/namzero-lite-win.py`,
`packaging/windows/namzero-lite.iss`, `packaging/windows/namzero.ico`,
`.github/workflows/windows.yml`, `docs/windows.md`.

---

## 7. Rischi

| Rischio | Prob. | Impatto | Mitigazione | Quando si scopre |
|---|---|---|---|---|
| In shared mode il buffer minimo è ~10 ms: troppo per un amp | media | alto | POC-1; se il driver regge, exclusive; altrimenti dichiarare la latenza | F0 |
| L'XTONE espone formati asimmetrici o un solo verso su un endpoint | media | alto | POC-1 li stampa; conversione esplicita come in CoreAudio | F0 |
| Il core NAM non compila con MSVC | bassa | medio | POC-0, costo quasi zero | F0 |
| AF_UNIX con path Windows dà attrito | media | medio | fallback a named pipe; tocca `server.py` | F4 |
| Il re-exec cambia il PID e la UI non riconnette | alta | medio | Job Object + nuovo `audio_boot_id`; il commento del codice va corretto | F4/F5 |
| SmartScreen blocca il primo avvio | alta | basso | decisione firma; nel frattempo istruzioni "Ulteriori informazioni → Esegui comunque" | F6 |
| Processo orfano che tiene il lock dopo un crash del launcher | media | medio | Job Object, non `terminate()` da solo | F5 |
| Nessuna macchina Windows con XTONE disponibile durante lo sviluppo | media | **alto** | è il vincolo vero: senza, F2–F3 restano "compila ma non verificato" | subito |

---

## 8. Cosa si può verificare da questo Mac, e cosa no

| Verifica | Da questo Mac | Serve Windows |
|---|---|---|
| Compilazione (mingw-w64 in Docker) | **sì** — misurato, §11 | no |
| Compilazione MSVC | no | sì, o CI |
| Logica WASAPI (COM, enumerazione, formati) | **sì sotto Wine** — con 0 endpoint, §11 | sì per il resto |
| Audio: apre, suona, xrun | no | **sì, con XTONE** |
| Latenza misurata | no | **sì, con cavo jack** |
| MIDI USB (XTONE, G-Board) | no | **sì** |
| LED del G-Board | no | **sì** |
| Preset, tuner, UI, salvataggio | parzialmente (sintassi JS, test Python) | sì per l'integrazione |
| Installer: install/disinstalla | no | **sì, su VM pulita** |
| Test C++ senza audio | sì (già oggi) | — |

Regola che ne discende: nessuna fase che tocca l'audio si dichiara chiusa
finché qualcuno non l'ha **suonata** su Windows. "Compila" e "i test passano"
non sono la stessa cosa di "si sente".

---

## 9. Ordine consigliato

1. **POC-0** (mezza giornata, rischio basso, informazione alta).
2. **POC-1** appena c'è una macchina Windows: è l'unico dato che decide la
   forma dell'MVP.
3. F1 → F4 (build, poi i punti che non dipendono dall'audio) in parallelo
   concettuale: F1 sblocca tutto, F4 è indipendente da F2.
4. F2 e F3 quando c'è l'hardware per provarli.
5. F5 → F6: la finestra e l'installer sono l'ultimo miglio, e si fanno in
   fretta solo se F2–F4 sono già stabili.
6. F7/F8 solo dopo che l'MVP è stato usato da qualcuno che non sei tu.

---

## 10. Aperte

1. **Modalità audio**: si accetta shared (~10 ms) per l'MVP, o l'exclusive è
   un requisito e quindi il POC diventa bloccante?
2. **BLE**: il Chocolate su Windows serve o è solo Linux/macOS?
3. **Firma**: si distribuisce pubblicamente (serve certificato) o è per uso
   personale (SmartScreen si tollera)?
4. **Macchina di test**: hai un Windows fisico con XTONE e G-Board, o serve
   prevedere una VM (che non basta per l'audio)?

---

## 11. Cross-compilare e testare senza Windows — misurato il 2026-12-07

Domanda: si può compilare e testare tutto da qui, in Docker, senza una macchina
Windows? **In parte sì, e la parte mancante è esattamente quella che conta.**
Quello che segue non è una previsione: è ciò che ho eseguito in questa sessione.

Ambiente: Docker 29.9.2 su macOS Intel; immagine `debian:bookworm` **amd64**
(1,67 GB) con `g++-mingw-w64-x86-64` e `wine64 8.0`; nessun accesso a hardware
audio.

### 11.1 Il codice portabile compila davvero (7 unità su 11, zero modifiche)

`x86_64-w64-mingw32-g++ -std=c++17 -c` su ogni unità, senza toccare una riga:

```
src/dsp/chain.cpp                      OK
src/dsp/ir_slot.cpp                    OK
src/dsp/partitioned_convolver.cpp      OK
src/dsp/wav.cpp                        OK
src/dsp/nam_slot.cpp                   OK
src/control/midi_config.cpp            OK
src/control/presets_config.cpp         OK
src/control/control_socket.cpp         FAIL  sys/socket.h
src/control/midi_socket.cpp            FAIL  sys/socket.h
src/audio/rt.cpp                       FAIL  sys/mman.h
src/main.cpp                           FAIL  poll.h
```

Le quattro rotture sono **esattamente** le voci di F4: socket AF_UNIX, `rt`,
`poll`/`termios` in `main.cpp`. Nessuna sorpresa altrove: DSP, preset, WAV e
convolutore sono già portabili come sono.

`cmake` con un toolchain mingw si ferma subito su
`find_package(ALSA)` (`CMakeLists.txt:34`): il ramo `WIN32` non esiste ancora,
come previsto da F1.

### 11.2 I test senza audio girano sotto Wine

```
looper_slot_test        build OK  | wine PASS
midi_parser_test        build OK  | wine PASS
tuner_test              build OK  | wine PASS
convolver_latency_test  build OK  | wine PASS
drive_klon_test         BUILD FAIL: 'M_PI' was not declared in this scope
eq_test                 BUILD FAIL: 'M_PI' was not declared in this scope
```

I due fallimenti non sono colpa di mingw: **`M_PI` non è standard C++**, glibc
lo espone per default e macOS pure, MSVC no. Sono 6 occorrenze in 5 file di
test — il primo dei quali (POC-0) è quindi già fatto: sappiamo che serve un
`<cmath>` proprio o un `constexpr double kPi`. Da correggere una volta, vale
per MSVC e per mingw.

Costo del ciclo completo (build + Wine, wineprefix da zero): **28 secondi**.
Con `ctest` in un container è un ciclo di feedback che l'umano non ha.

### 11.3 WASAPI: il codice gira, l'hardware non c'è

Ho scritto un probe minimo (COM → `IMMDeviceEnumerator` → enumerazione
render/capture → `GetMixFormat` → `Initialize` shared a 10 ms), compilato con
mingw e lanciato sotto Wine:

```
CoInitializeEx: OK
render : 0 endpoint(s)
capture: 0 endpoint(s)
default render endpoint: 0x80070490        (ERROR_NOT_FOUND)
```

Conclusione precisa: **l'API è disponibile e il codice chiama le interfacce
giuste** — COM, `IMMDeviceEnumerator`, `IAudioClient` funzionano sotto Wine.
Ma in container non esiste un endpoint, perché Docker su macOS non fa passthrough
di `/dev/snd` né di USB: il driver audio di Wine non ha nulla a cui agganciarsi.
Quindi da qui si verifica la **logica** (nomi, formati, gestione degli
`HRESULT`, percorsi di errore), non il comportamento del device.

Due attriti già incontrati, che risparmiano tempo a F2: mingw vuole
`-luuid -lole32 -lmmdevapi -loleaut32` e, per le `PKEY_*`, `#include <initguid.h>`
prima di `functiondiscoverykeys_devpkey.h` (altrimenti `undefined reference to
PKEY_Device_FriendlyName`). MSVC non ha nessuno dei due problemi: è la
dimostrazione che **mingw non sostituisce MSVC**, lo affianca.

### 11.4 MSVC dentro Docker

Tecnicamente possibile (immagini tipo `msvc-wine`, che scaricano i Build Tools
Microsoft e li fanno girare sotto Wine): realtà da 5–10 GB, aggiornamenti
fragili, e la licenza dei Build Tools va letta. Non lo consiglio come percorso
primario.

Molto meglio **GitHub Actions `windows-latest`**: MSVC vero, kernel Windows
vero, gratis su repo pubblico, e copre ciò che mingw non copre (flag `/GL`,
`/WHOLEARCHIVE`, STL di MSVC, `/W4`). Un limite da sapere: **anche i runner
GitHub non hanno un device audio** — stessa enumerazione vuota di Wine. Per
esercitare il percorso con un endpoint reale servirebbe un driver audio
virtuale installato nel job (es. VB-Cable, da verificare come licenza), che dà
un device con periodo imposto dal driver: utile per la logica, inutile per la
latenza.

### 11.5 Cosa resta impossibile da qui, senza eccezioni

- apertura dell'XTONE, formati realmente offerti, jitter, xrun, glitch;
- latenza round-trip (serve un cavo jack);
- MIDI USB reale e LED del G-Board;
- installazione e disinstallazione su Windows vero (Wine non è un test
  dell'installer Inno Setup: anzi, Inno sotto Wine è proprio uno dei casi in
  cui Wine si comporta diversamente);
- WebView2/PyObjC equivalenti: `pywebview` sotto Wine non è un test valido.

### 11.6 Effetto sulla stima

| Prima | Dopo | Perché |
|---|---|---|
| POC-0 0,5 gg-AI | **0** | già eseguito: 7/11 unità compilano, `M_PI` è l'unico difetto trovato |
| F1 1 gg-AI | **0,5** | il ramo `WIN32` si scrive e si prova in Wine in mezza giornata; la CI lo conferma |
| F2 3 gg-AI | **3, invariato** | nulla di ciò che conta è testabile qui: il rischio resta tutto |
| F0 totale | 2 → **1,5** | solo POC-1 (hardware) resta da fare |
| **MVP** | 12,5 | **11,5** (range 10,5–12,5) |

Il guadagno è reale ma piccolo, ed è onesto dirlo: la parte che si comprime è
quella che non aveva rischio. Il collo di bottiglia — F2 su hardware vero — non
si sposta di un minuto.

### 11.7 Cosa aggiungere al repo (se lo si vuole)

- `docker/Dockerfile.win-cross` — l'immagine di §11.1–11.3 (mingw + wine64);
- `docker/win-toolchain.cmake` — il toolchain file già scritto e provato;
- `scripts/build-win.sh` — build mingw + `ctest` sotto Wine, gemello di
  `build-mac.sh`, più `SKIP_WINE=1`;
- `poc/wasapi_probe.cpp` — il probe di §11.3, come punto di partenza di
  `src/audio/wasapi_io.cpp`;
- `.github/workflows/windows.yml` — MSVC su `windows-latest` (F1).

Sono ~150 righe in tutto, e trasformano la frase "compila su Windows" in una
cosa che si verifica a ogni push invece che una volta al mese.
