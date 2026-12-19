# namzero-lite su macOS

Stessa applicazione, stesso motore, stessa web UI della versione Linux. Cambiano
solo i due pezzi che toccano il sistema operativo: **l'audio** e il **MIDI**. Il
resto - catena DSP, preset, NAM, IR, accordatore, looper, meter - è lo stesso
codice e gli stessi file.

## Cosa c'è

- Finestra nativa con **WKWebView** (non un browser esterno)
- Icona di namzero-lite nel Dock, nel Finder e in Cmd-Tab: la `.icns` sta nel
  bundle e l'app la imposta **esplicitamente** come icona del processo
  (`NSApplication.setApplicationIconImage`). Serve perché `Contents/MacOS/
  namzero-lite` è uno script che fa `exec` del Python del venv, che vive in
  `~/Library/Application Support`: dopo l'`exec` il processo non è più
  l'eseguibile del bundle e macOS andava a prendere l'icona associata al
  processo (quella vecchia, rimasta in cache). Se dopo un aggiornamento compare
  ancora l'icona precedente, è la cache di LaunchServices:
  `touch /Applications/namzero-lite.app && killall Dock`.
- Audio **CoreAudio** su una sola interfaccia full-duplex, con periodo
  configurabile dalla UI (16..2048 frame; 64 frame = 1,33 ms)
- **MIDI** via CoreMIDI: footswitch, expression, LED del G-Board
- Preset, modelli `.nam` e IR `.wav` nella home dell'utente, come su Linux
- Nessun `sudo`, nessun servizio di sistema: un `.app` e una cartella dati
- **Dialoghi e file nella finestra**: i `confirm()`/`prompt()` delle pagine e i
  pulsanti *Nuovo*, *Elimina*, *Importa* ed *Esporta* passano da un
  `WKUIDelegate` (`packaging/macos/namzero-lite-wkdelegate.py`). Senza, WebKit
  risponde "annulla" da sola: i pulsanti si premono e non succede niente, senza
  nessun errore. **Esporta apre il pannello di salvataggio** di macOS (parte da
  `~/Downloads`, nome del preset già scritto), quindi la cartella la scegli tu;
  annullare il pannello annulla il download. L'import apre il pannello di scelta
  file. Se un download fallisce (cartella non scrivibile, annullato) il motivo
  finisce nel log invece di restare muto.

  Una nota che vale per chi tocca quella pagina: **la conferma dell'import sta
  dopo la scelta del file, non prima**. In WKWebView un dialogo modale
  (`confirm`) consuma il "gesto utente", e il `click()` programmatico
  sull'`<input type=file>` che segue non apre più il pannello: WebKit non
  chiama nemmeno il delegato. Con il `confirm` davanti, *Importa* sembrava
  morto. Se serve una conferma, va messa dopo.
  La prova che tiene onesta questa parte è `test/webview_macos_test.py`: carica
  la pagina dentro una WKWebView vera e preme i pulsanti (serve macOS + PyObjC,
  quindi non sta in `ctest`).

Non c'è invece: il pannello WiFi (su un Mac non c'è un access point), il
servizio systemd, il pacchetto debconf. Il tab WiFi si nasconde da solo perché
la web UI riconosce macOS come "desktop".

## Installazione

```sh
./scripts/build-mac.sh          # compila, esegue i test, crea dist/namzero-lite.app
./scripts/install-mac.sh        # copia in /Applications e prepara il venv Python
```

`install-mac.sh` non usa `sudo`: se `/Applications` non è scrivibile installa in
`~/Applications`. Non modifica niente fuori da:

```
/Applications/namzero-lite.app            (o ~/Applications)
~/Library/Application Support/namzero-lite/venv    (PyObjC)
~/.config/namzero                          (configurazione)
~/.local/share/namzero                     (modelli, IR, backup)
~/.local/state/namzero                     (log)
```

Per disinstallare: trascina il `.app` nel cestino e cancella quelle tre
cartelle.

### Primo avvio: due permessi di macOS

1. **Microfono.** Al primo avvio macOS chiede l'accesso al microfono. È
   necessario: l'ingresso della chitarra passa da lì. Se il dialogo non compare
   (per esempio perché l'app è stata lanciata da uno script o da un terminale
   remoto), l'apertura del device resta **bloccata** in attesa di una risposta
   che non arriva: si vede il motore fermo prima della riga `audio:` nel log.
   Rimedio: Impostazioni di Sistema → Privacy e sicurezza → Microfono, e
   abilitare namzero-lite.
2. **Applicazione non firmata.** Il bundle è firmato ad-hoc, non con un
   certificato Apple: al primo avvio serve click destro sull'app → **Apri**.
   La firma vera richiede un account sviluppatore a pagamento e la
   notarizzazione: è un passo separato, non ancora fatto.

## MIDI: far vedere la G-Board

Su macOS **non serve nessun bridge**: CoreMIDI vede i device MIDI USB e BLE in
modo nativo, quindi la G-Board compare come sorgente esattamente come l'XTONE.
Se la pedaliera è collegata, macOS la vede già: non c'è niente da installare né
da accoppiare a mano.

Il punto che conta è **il nome**. Su Linux i device MIDI si chiamano
`hw:XTONE`, `hw:V106`; su macOS hanno il nome del prodotto, per esempio
`iCON G_Boar V1.03`. `midi.json` va quindi configurato con il nome reale:

```json
{
  "devices": ["iCON G_Boar"],
  "gboard": { "device": "iCON G_Boar" }
}
```

La corrispondenza è per sottostringa e senza distinzione di maiuscole, quindi
`"iCON G_Boar"` trova `"iCON G_Boar V1.03"` e non serve copiare la versione del
firmware. Il file da modificare è `~/.config/namzero/midi.json`.

I nomi esatti compaiono nel log del launcher quando un device configurato non
corrisponde (`disponibili: "SE49 MIDI1", "iCON G_Boar V1.03"`), oppure in
Configurazione MIDI audio → Finestra → Mostra MIDI Studio.

**Perché non c'è più un fallback automatico**: prima un nome che non
corrispondeva veniva interpretato come "prendi la prima sorgente disponibile".
Serviva a far funzionare una config nata sul Pi, ma su un Mac con più di un
device significa collegarsi a quello sbagliato — con la G-Board capitava
proprio questo: `hw:XTONE` e `hw:V106` finivano entrambi su una tastiera. Ora
un nome che non corrisponde dà un errore che elenca i nomi veri, e
l'automatismo resta solo quando il sistema espone **un solo** endpoint (lì non
c'è ambiguità).

## Perché il codice è cambiato poco

Il motore aveva già il seam giusto: `main.cpp` parla con una sola classe di
I/O, `AlsaDuplex`. Il porting è stato aggiungere `CoreAudioDuplex` con la
**stessa superficie** (`open`/`close`/`online`/`read_i32`/`write_i32`/
`recover`/`prime_playback`), e scegliere quale usare con una `using`:

```cpp
#if defined(__APPLE__)
using AudioEngine = namzero::CoreAudioDuplex;
#else
using AudioEngine = namzero::AlsaDuplex;
#endif
```

Il loop audio, la catena e i preset non sanno quale backend stanno usando.

### La differenza strutturale

Su ALSA **il motore chiama**: `read_i32` si blocca finché il periodo non c'è.
Su CoreAudio **il device chiama**: un IOProc viene invocato ogni periodo e deve
rispondere subito. Il ponte sono due anelli single-producer/single-consumer:

```
IOProc ----capture----> [anello in]  ---> read_i32
IOProc <---playback---- [anello out] <--- write_i32
```

Regole che tengono sano il callback: nessun lock, nessuna allocazione, nessuna
syscall bloccante al suo interno; la sveglia del thread del motore è un
semaforo Mach (`semaphore_signal` non blocca mai chi lo segnala, a differenza
di una condition variable); gli indici degli anelli sono atomici con
release/acquire.

### Il realtime è diverso

Su macOS `mlockall` non esiste ("Function not implemented", verificato) e
`SCHED_FIFO` non è negli header pubblici. Il sostituto è
`thread_policy_set(THREAD_TIME_CONSTRAINT_POLICY)`, con periodo, tempo di
calcolo e scadenza derivati dal periodo audio reale.

### Cose che non esistono e non servono

- **Il bridge BLE non serve**: CoreMIDI vede i device BLE MIDI in modo nativo.
  Il Chocolate compare come sorgente come l'XTONE.
- **`plughw` non esiste**: i device si aprono per nome, e la UI lo sa (niente
  varianti "hw/plughw" nel selettore).
- **`/proc/self/exe` non esiste**: il re-exec al cambio preset usa
  `_NSGetExecutablePath`.

## Verifiche fatte

Su Mac Intel (x86_64), macOS 14.8.2, Scarlett Solo USB:

- `ctest`: **15/15** (gli stessi test del Pi e di Ubuntu)
- Motore: **48000 Hz, periodo 64 frame, 0 xrun** su ~4000 blocchi,
  max blocco 0,14 ms su un periodo di 1,33 ms
- MIDI: verificato con una sorgente CoreMIDI virtuale che invia CC 20 (drive),
  CC 44 (boost), CC 10 (mod) - il motore reagisce come su Linux
- `build-mac.sh`: bundle completo (motore, web UI, `config/`, modelli, IR,
  `.icns`) + bundle plugin AU/VST3 con server web e runtime Python, firma ad-hoc,
  `check-web-js.sh` a posto
- `package-mac.sh`: pacchetto di installazione `.pkg` (Installer nativo) con
  app desktop + plugin AU/VST3; `pkgbuild`/`productbuild`, logo e icona nelle
  pagine di benvenuto, postinstall che aggiorna LaunchServices
- Icona: la `.icns` del bundle hash-a uguale a quella del repo, e NSImage la
  legge con 10 rappresentazioni (16…1024 px) prima di impostarla come icona
  del processo; l'aspetto in Dock e Cmd-Tab non è verificabile visivamente da
  una sessione senza desktop
- Finestra: WKWebView carica la UI (processi WebKit e connessioni al web server
  osservati), non verificabile a schermo da una sessione senza desktop

## Cosa non è ancora stato provato

- **Latency percepita con la chitarra in mano.** I numeri ci sono, l'orecchio
  no: è la prova che serve per dire se il modello a callback va bene o se
  conviene passare a un ring buffer più profondo (+1 periodo).
- Apple Silicon: il codice è portabile, ma il binario qui è x86_64. Un
  universale è `-arch x86_64 -arch arm64` in fase di build.
- Firma e notarizzazione per distribuire ad altri.
