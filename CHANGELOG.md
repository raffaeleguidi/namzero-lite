# Changelog

Le release sono su <https://github.com/raffaeleguidi/namzero-lite/releases>.
Qui c'è la sintesi: i dettagli (misure, motivazioni, limiti noti) stanno nelle
note di ogni release.

Formato: [Keep a Changelog](https://keepachangelog.com/it/1.1.0/), versioni
[SemVer](https://semver.org/lang/it/).

## [0.3.5] — 2026-12-30

Correzioni WiFi/UI dopo la prova sul Pi, input trim globale e compensazione di
delay/wah.

### Aggiunto

- **Input trim globale** (`eq.input_db` in `presets.json`, -24..+24 dB, default
  0 dB): guadagna il segnale prima della catena, quindi cambia anche quanto
  spingono drive e amp. Nella web UI è il cursore verticale `input` a sinistra
  delle bande dell'EQ globale. Il box **Boost**, con una sola manopola, è stato
  ristretto.

### Modificato

- **Delay e wah non abbassano più il volume**: compensazione fissa automatica,
  come la normalizzazione del tremolo. Il delay si normalizza sulla potenza
  media attesa in uscita (`(1-mix)² + mix²/(1-fb²·h2)`): il dry non cala più di
  `(1-mix)` e il livello resta quello d'ingresso a ogni mix/feedback (a mix 0 la
  correzione vale 1). Il wah (blocco `filter`) ha +3 dB fissi sul solo wet:
  il bandpass a `mix: 1` perdeva 3-7 dB in media sul segnale della chitarra.
  Nuovo test `delay_level`; aggiornato il limite di `wah_tone_test`.

### Corretto

- **Impostazioni → WiFi non funzionava**: la rimozione del pannello Accordatore
  aveva portato via anche `function $()` da `settings.html`; tutto lo script
  della pagina si fermava (`ReferenceError`), quindi niente elenco reti né
  pulsante Aggiungi. Ripristinato, tolti HTML/tab orfani e `tuner` da `TABS`.
- **`namzero-wifi` staccava la WiFi di casa all'avvio**: ora aspetta fino a
  25 s che NetworkManager porti su la STA prima di decidere l'AP di fallback.
- Campo password WiFi (`w-pass`) di tipo `password`.

## [0.3.4] — 2026-12-21

Correzione dell'installer Linux: l'upgrade da un'installazione manuale da
checkout (o da una versione precedente) ora sostituisce davvero i servizi.

### Corretto

- **Il postinst mette da parte le unit systemd in `/etc/systemd/system/`**
  (create da `scripts/install.sh`): avevano precedenza su quelle del pacchetto
  in `/lib/systemd/system/`, così dopo l'aggiornamento `namzero-web` restava
  il vecchio processo su `/home/pi/namzero-lite` e la web UI sembrava di
  diverse versioni prima. Ora vengono fermate, salvate in
  `/var/lib/namzero/backups/systemd/` e riavviate quelle del pacchetto
  (`/opt/namzero-lite`).
- Sul Pi/arm64 le dipendenze GUI (`python3-gi`, `gir1.2-gtk-3.0`,
  `gir1.2-webkit2-4.1`) sono nei `Suggests`: niente download di ~250 MB di
  WebKit in modalità servizio.

## [0.3.3] — 2026-12-19

Release del plugin macOS: la stessa Engine del motore standalone ora gira
dentro GarageBand (AU) e nei DAW VST3, con la web UI incorporata.

### Aggiunto

- **Plugin AU + VST3 macOS** (`namzero-lite.component` / `namzero-lite.vst3`) con
  la **web UI incorporata** (JUCE WebBrowserComponent/WKWebView) e un **server
  Python figlio** nel bundle del plugin (`Contents/Resources/server/web`,
  runtime Python portabile in `Resources/python`). Nessuna app esterna
  necessaria: clicchi il plugin nel DAW e la finestra del host mostra la GUI.
- **Cambio preset in-process** nel plugin/Engine: doppia catena con crossfade
  di 25 ms, niente re-exec; i globali di `presets.json` (gate/boost/eq/tuner/
  looper/nam) sono allineati al standalone.
- **Multi-istanza** nel manager GUI (iid `pid-N`, `?instance=last` di default =
  ultima GUI aperta, `/api/instances`); **accordatore e meter** anche nel
  plugin (tap dry lock-free + thread di analisi).
- **Resampling** al rate del host: IR ricampionata, modello NAM al suo rate di
  training con `ResamplingContainer` (Lanczos) e latenza dichiarata.
- **Installer macOS `.pkg`** (Installer nativo, con logo e icona) che installa
  app desktop/standalone, AU e VST3; `scripts/package-mac.sh`.

### Corretto

- Accordatore: default La4 **440 Hz** (era 415.3 in config di fabbrica),
  comando **Muto** applicato anche nel plugin (rampa 4 ms), controlli
  riferimento/transpose spostati nella modale dell'accordatore (via da
  Impostazioni).
- Standalone: il launcher riavvia il motore all'apertura; `?instance=last`
  senza plugin collegati ricade sul device fisso.
- Fix build Linux arm64/amd64 (plugin JUCE solo macOS, `-fsigned-char` per
  aarch64, `--whole-archive` per `nam_resample_test`).

## [0.3.2] — 2026-12-13

Seconda correzione audio, dal log di una prova reale su Windows: periodo
**1056 frame** (22 ms), buffer 3168 (66 ms), latenza dichiarata 67 ms ma
percepita «oltre un secondo».

### Corretto

- **L'accumulo dell'anello diventava latenza permanente.** Il device scrive e
  il motore legge un periodo per volta: se il motore resta indietro (all'avvio,
  mentre prepara MIDI e socket, o durante uno stallo) l'eccedenza si accumula e
  non si smaltisce più. Fino a 66 ms di ritardo in più, oltre all'audio che
  esce a blocchi già passati. Ora il primo read riallinea sempre, e dopo si
  riallinea oltre i due periodi di accumulo, contandolo come overrun.
- **La latenza dichiarata era sbagliata**: divideva per 48000 anche con il
  device a 44100 (un avvio del log: 60,62 ms dichiarati contro 65,99 reali) e
  non contava il priming, che su WASAPI resta davanti all'audio (22 ms).
  Inoltre sommava la **capacità** dell'anello (periodi × periodo) come se
  fosse sempre piena: diceva 66 ms dove se ne sentono 45, facendo sembrare
  latenza quello che è margine. Ora stampa periodo + priming + catena, con il
  margine a parte.
- Guida **`docs/focusrite-windows.md`**, inclusa nello zip come
  `LATENZA-WINDOWS.md`: cosa toccare su Windows (device predefinito, mixer
  virtuali ASUS, formato a 48 kHz, effetti disattivati), cosa non serve
  cambiare, e la latenza attesa per ogni periodo.

### Noto

- La Focusrite dell'utente espone un periodo di **1056 frame (22 ms)**, non i
  480 (10 ms) ipotizzati: il pavimento del WASAPI condiviso su quella macchina
  è più alto di quanto pensassi. Il buffer di 3 periodi (66 ms) è quindi la
  voce più grossa, ed è l'unico parametro che l'utente può abbassare da
  Impostazioni → Interfaccia audio.

## [0.3.1] — 2026-12-13

Release di correzione **audio**, nata da una prova su Windows: «lag altissimo»
e «con l'IR accesa fa parecchi click e pop». Erano due difetti veri, non una
questione di carico della CPU.

### Corretto

- **L'IR faceva click** a ogni periodo quando la lunghezza del blocco audio non
  è multipla di 64. Su Linux e macOS il periodo è 64 (nessun problema), su
  WASAPI lo impone il sistema (480 frame = 7,5 blocchi da 64): l'uscita del
  convolutore correva avanti all'ingresso e i campioni in eccesso venivano
  buttati, un buco 100 volte al secondo. Ora il convolutore accetta qualunque
  lunghezza e dichiara **un blocco di latenza** (1,33 ms), che la catena conta
  (prima diceva zero).
- **10 ms di latenza in meno su WASAPI**: l'anello di uscita veniva riempito
  con due periodi di silenzio, che stanno *davanti* all'audio e restano lì. Su
  WASAPI il periodo è il buffer dell'engine (10 ms), quindi erano 20 ms di
  ritardo puro. Ora si prime un periodo, con un tetto di 10 ms: su ALSA e
  macOS non cambia niente (2,7 ms).
- **Priorità del thread del device WASAPI**: era a priorità normale. Un DPC o
  un altro processo potevano ritardarlo oltre il periodo, svuotare l'uscita e
  far sentire un click. Ora è `TIME_CRITICAL`, come il thread DSP.

### Noto

- **L'app non usa ASIO**: passa da WASAPI in modalità condivisa, quindi il
  mixer di Windows impone il suo periodo. Avere i driver ASIO Focusrite
  installati non cambia il percorso. Il pavimento resta ~21 ms con l'IR;
  scendere più giù richiede la modalità esclusiva o un backend ASIO, che non
  sono in questa release.

## [0.3.0] — 2026-12-13

Prima release con le **viste per suonare**, un effetto nuovo e i pulsanti dei
preset che funzionano nell'app macOS.

### Aggiunto

- **Chorus** nello slot Mod, ispirato al BOSS CE-2: due linee di ritardo in
  antifase, 6 ms di pre-delay con corsa ±3,5 ms, nessuna retroazione. Tipo in
  fondo alla tabella: gli indici dei quattro tipi storici (e quindi i LED della
  G-Board) non cambiano.
- Vista **Stomp**: un blocco per effetto della catena (Comp, Filter, Drive,
  Mod, Delay, Reverb, Boost), spenti nello stesso colore molto desaturato, tap
  per accendere/spegne, variante attiva sotto il nome (`klon`, `chorus`,
  `ping-pong`…). Filter è solo indicatore: si accende con l'auto-engage.
- Vista **Preset**: tutti gli slot a blocchi con numero e nome, quello in onda
  riempito d'accento; sceglierne uno cambia preset e porta alla Stomp.
- Menu **⋯** nella pedaliera per Nuovo / Elimina / Esporta / Importa: su
  schermi stretti i quattro pulsanti non ci stavano sulla riga.

### Corretto

- **macOS, i quattro pulsanti dei preset non facevano niente**: la WKWebView
  non aveva un `WKUIDelegate`, quindi WebKit chiudeva da sola `confirm()` e
  `prompt()` con "annulla". Ora ci sono i dialoghi veri, il pannello di scelta
  file (Importa) e quello di salvataggio (Esporta, in `~/Downloads`).
- **La rotella restava a schermo** dopo Esporta: `web/ui.js` la mostrava su
  ogni `<a href>`, e un `<a download>` non naviga.
- **Esporta a volte non scaricava** (cache sull'URL e un solo riferimento al
  download in corso) e il nuovo preset **nasceva in fondo** alla lista invece
  che accanto all'originale.
- **Windows, la UI non comandava il motore**: il Python ufficiale non espone
  `AF_UNIX` (CPython compila `_socket` con `_WIN32_WINNT = Windows 8`). Il
  canale di controllo su Windows ora è TCP su `127.0.0.1` con porta effimera.
  Era già uscita come 0.2.3, solo Windows.
- Un tipo nuovo che nessuno aggiornava nei tre elenchi (motore, menu della UI,
  validazione del server) ora fa fallire `ctest` invece di sparire in silenzio;
  `--print-config` stampa il tipo vero invece di "tremolo" per ogni tipo non
  elencato.

### Noto

- Windows: provato sotto Wine e in end-to-end con la UI, non su Windows vero.
- Linux desktop (GTK): *Esporta* probabilmente non salva (WebKitGTK senza
  gestore di download). Non verificato.

## [0.2.3] — 2026-12-13

Solo Windows. Il canale di controllo passa da AF_UNIX a **TCP su `127.0.0.1`**,
con la porta scritta in `%TEMP%`: la UI può finalmente comandare il motore
(cambio preset, Applica audio, Salva opzioni, tuner, looper). Linux e macOS
invariati.

## [0.2.2] — 2026-12-09

Controllo MIDI della pedaliera: mappature che non si potevano togliere,
doppioni che spegnevano un comando in silenzio, LED che accendevano il tasto
sbagliato (ora la nota viene dalla riga mappata, non dall'indice del tipo).

## [0.2.1] — 2026-12-08

- **Un set di parametri per ogni variante** di mod/drive/delay: cambiando tipo
  il motore applica i default di quel tipo, `↺` resetta solo la variante
  attiva, il salvataggio scrive tutti i set. I preset vecchi suonano uguali.
- **Windows**, come pacchetto portabile (motore nativo WASAPI + UI nel browser,
  nessuna installazione).
- UI: manopole (`web/knob.js`), scorrimento della pedaliera con la rotella,
  tabella MIDI con *learn* e trigger da CC o Program Change, elenco device
  audio dal motore.
- Motore: `level_db` per compensare i tipi di mod che perdono livello, gate
  globale con release lungo, statistiche dei glitch.

## [0.2.0] — 2026-12-08

Prima release multipiattaforma: Raspberry Pi (arm64) e Linux desktop (amd64)
come pacchetti `.deb` con modalità desktop/servizio, macOS come `.app`.

[0.3.2]: https://github.com/raffaeleguidi/namzero-lite/releases/tag/0.3.2
[0.3.1]: https://github.com/raffaeleguidi/namzero-lite/releases/tag/0.3.1
[0.3.0]: https://github.com/raffaeleguidi/namzero-lite/releases/tag/0.3.0
[0.2.3]: https://github.com/raffaeleguidi/namzero-lite/releases/tag/0.2.3
[0.2.2]: https://github.com/raffaeleguidi/namzero-lite/releases/tag/0.2.2
[0.2.1]: https://github.com/raffaeleguidi/namzero-lite/releases/tag/0.2.1
[0.2.0]: https://github.com/raffaeleguidi/namzero-lite/releases/tag/0.2.0
