# Ipotesi: namzero-lite come plugin (VST3 / AudioUnit)

> **Stato: analisi preliminare, non verificata sul campo.**
> Documento di valutazione scritto il 2026-12-10 leggendo il codice esistente.
> Nessuna riga di codice è stata modificata. Le stime di tempo sono giudizi,
> non misure. Da rivedere quando/se si decide di procedere.

Domanda di partenza: mettere tutto dentro un plugin VST3 e/o AudioUnit è
un'operazione complessa?

Risposta breve: **non è complesso dal lato DSP, è complesso dal lato
"prodotto"** — e la parte costosa non è quella che sembrerebbe.

---

## 1. Cosa c'è già di favorevole

Il motore è messo meglio di quanto `src/main.cpp` (4.890 righe) faccia
pensare. Verificato leggendo i file:

- `src/dsp/slot.h` definisce un'interfaccia pulita: `prepare(sample_rate,
  max_frames)`, `process(float* interleaved, frames)`, `reset()`,
  `latency_frames()`. È già la forma di un `processBlock`.
- `Chain::process()` (`src/dsp/chain.h`) lavora in-place su buffer interleaved
  stereo e sa dichiarare la latenza totale. **Nessuna dipendenza** da ALSA /
  CoreAudio / WASAPI: i backend sono già isolati dietro `AlsaDuplex`,
  `CoreAudioDuplex`, `WasapiDuplex`, e `main.cpp` non sa quale stia usando.
- I parametri degli slot sono già `std::atomic` (es. `drive_slot.h`):
  il pattern control-thread → audio-thread che serve all'automazione esiste.
- I preset sono JSON: mappano quasi direttamente su
  `getStateInformation` / `setStateInformation`.
- Il NAM core è lo stesso che gira dentro plugin reali (deriva da iPlug2, e
  `.nam/Dependencies/AudioDSPTools` include già un `ResamplingContainer`).

Quindi **non è un porting**: è un secondo front-end sopra lo stesso motore.

## 2. Ostacoli reali, in ordine di costo

### 2.1 Spezzare `main.cpp` (1-2 settimane)

Oggi nello stesso file convivono parsing config, preset I/O, mapping MIDI,
control socket, glue della web UI e loop audio. Serve estrarre una classe
`Engine` con `prepare(rate, maxBlock)` / `processBlock(...)` / `setParam(...)`
e lasciare `main.cpp` come shell del standalone.
Lavoro noioso, a basso rischio, ma va fatto. **È il primo passo naturale**
e vale da solo, anche se il plugin non si facesse mai.

### 2.2 Il cambio preset oggi è un `execv` (rischio alto)

`src/main.cpp:4852` — il cambio preset ri-esegue il processo. In un plugin è
inaccettabile. Va sostituito con: costruzione della catena su un thread di
controllo e swap con crossfade verso l'audio thread. Anche
`chain.clear()`/`add()` allocano: serve doppio buffer o swap differito.
È il punto più delicato del motore insieme al precedente.

### 2.3 Sample rate non più fisso (1 settimana, con trappola)

`kAudioRate = 48000` (`src/audio/audio_defaults.h:15`) è sparso, ma quasi tutti
gli slot leggono il rate in `prepare()` e sono già corretti. Le eccezioni vere:

- `src/dsp/ir_slot.cpp:15` **rifiuta** IR diverse da 48 kHz. In un DAW a 44.1
  kHz l'IR semplicemente non carica: serve ricampionamento.
- `NamSlot` espone già `expected_sample_rate()`; a 88.2/96 kHz serve un
  resampler attorno al modello (la dipendenza NAM lo fornisce già).

### 2.4 Modello dei parametri (1-2 settimane, il più antipatico)

Oggi ogni tipo di drive/mod/delay porta con sé *il suo* set di parametri e i
suoi default, e cambiando tipo i parametri cambiano significato. VST3 e AU
vogliono invece un elenco fisso, stabile e ordinato.

Via pragmatica (coerente col JSON attuale): ID fissi per slot (~6-8 parametri
ciascuno) il cui significato dipende dalla variante, con la UI che rietichetta.
Totale ~60-80 parametri: nessun problema tecnico, ma **la tabella degli ID va
decisa subito**, perché cambiarla dopo rompe l'automazione dei progetti già
salvati.

### 2.5 MIDI e stato

- MIDI dal host (`IEventList` in VST3, `MusicDeviceMIDIEvent` in AU) entra nel
  `midi_config` esistente: tabella CC e *learn* si riusano.
- **Non** si riusano i LED della G-Board né il bridge BLE (irrilevanti dentro
  un DAW).
- Stato: i percorsi di modelli e IR non possono essere relativi alla cwd.
  O si incorporano i file nello stato (stile `.nam` embedded), o si gestiscono
  percorsi assoluti con fallback esplicito.

### 2.6 La UI — qui sta il grosso del lavoro

`web/index.html` (1.441 righe) + `web/settings.html` (2.031) +
`web/server.py` (2.333) sono un'app locale che parla JSON su una Unix socket.
Dentro un plugin quella socket non ha senso (istanze multiple, path per-utente,
DAW sandboxed). Due strade:

- **WebView embedded** (JUCE `WebBrowserComponent`, o iPlug2) con bridge
  diretto C++↔JS al posto della socket: si riusa tutto l'HTML/JS, si riscrive
  solo il trasporto. ~1-2 settimane.
- **UI nativa** rifatta da zero: 4-6 settimane, e si perde il lavoro fatto.

Non è un caso che il plugin diventi "complesso": è la UI, non il DSP.

## 3. Framework

Consiglio **JUCE** con CMake: un solo progetto genera VST3 + AU + standalone,
gestisce `setLatencySamples`, bypass del host, automazione,
`ScopedNoDenormals`, e ha il WebView.
Costo: licenza con soglia di fatturato (da verificare sui termini attuali se si
distribuiscono binari).

iPlug2 è più leggero e ha anch'esso WebView, ma è più "fai da te".
VST3 SDK puro + wrapper AU significa scrivere due volte lo strato host:
sconsigliato in questo caso.

Ordine pratico: **VST3 per primo** (copre tutti i DAW tranne Logic), AU subito
dopo per Logic/GarageBand, con `auval` come gate. Su macOS un solo build
produce entrambi.

## 4. Stima

- Prima versione funzionante in un DAW, UI web riusata via WebView:
  **4-6 settimane** di lavoro concentrato.
- Con UI nativa e packaging notarizzato pronto alla distribuzione:
  **10-12 settimane**.

Stime da prendere con le molle: sono giudizi su un codice letto, non su un
prototipo compilato.

## 5. Rischi e cose ancora da verificare

- **Cambio preset senza glitch** e **sample rate**: i due rischi maggiori.
  Nessuno dei due è un problema di ricerca, ma entrambi vanno provati con un
  host vero (Reaper è il più indulgente per il debug; Logic/AU il più severo
  su latenza e validazione).
- **Latenza interna dei modelli A2 full**: non ancora misurata. Se hanno
  latenza interna va dichiarata al host, altrimenti il plugin suona
  disallineato in parallelo ad altre tracce — un classico dei plugin NAM
  fatti in fretta.
- Licenza JUCE e termini di distribuzione dei binari.
- Comportamento in istanze multiple (stato globale in `main.cpp`:
  `g_midi`, `g_boost_on`, ... non sopravvive a più istanze nello stesso
  processo host).

## 6. Primo passo concreto, a basso costo

Estrarre la classe `Engine` da `src/main.cpp` **senza toccare il
comportamento**: i 20 test ctest restano il gate di non regressione.
È circa il 30% del lavoro ed è reversibile.

---

*Documento di ipotesi. Da rileggere prima di qualunque decisione.*
