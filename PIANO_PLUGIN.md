# Piano di implementazione — namzero-lite come plugin

> **Stato: piano redatto il 2026-12-16 sul branch `plugin`. Complemento operativo
> di `IPOTESI_PLUGIN.md` (che resta la valutazione di partenza): le decisioni di
> architettura discusse a voce sono qui fissate. Le fasi sono ordinate, con gate
> verificabili; le stime restano giudizi, non misure.**
>
> **Avanzamento (17-12-2026):** E1–E6 e I1–I5 eseguite e commitate.
> **Validato in GarageBand sul vivo**: plugin AU (auval PASS) con la Engine
> dentro, canale GUI client (porta fissa 51717), stato spinto dal plugin,
> comandi e **cambio preset in-process con crossfade** applicati dentro
> l'host a 44,1 kHz; IR e **modello NAM ricampionati al rate del host**
> (il modello resta al suo rate di training con Lanczos sui bordi);
> globali di presets.json allineati; multi-istanza per iid con bersaglio
> default = ultima GUI aperta; **I4**: bottone nel plugin ->
> namzero://instance/<iid> -> app desktop avviata da LaunchServices ->
> manager -> il plugin si riaggancia da solo -> web UI sull'istanza
> (validato dal vivo con l'app chiusa: LaunchServices la avvia). Il
> registro-file dell'E4 e' stato rimosso — il "registro" e' la tabella
> delle connessioni vive del manager. Test: ctest 31/31, e2e 18/18,
> auval PASS.
> **Deciso il 18-12 (root dati separate nel sandbox):** dentro GarageBand
> la HOME e' rediretta al container, quindi il plugin edita
> ~/Library/Containers/com.apple.garageband10/Data/.local/share/namzero
> mentre standalone/app desktop editano ~/.local/share/namzero. Le due
> radici restano VOLUTAMENTE separate (il probe ha provato che la sandbox
> consente anche letture della root reale, ma si tiene la separazione per
> non far sanguinare le modifiche da un contesto all'altro): allineamento
> manuale con rsync se serve. Fuori dal sandbox (device, DAW non
> sandboxati) i file sono gli stessi per costruzione (D7).
> Resta: I6 (Reaper/Logic, build universal, Windows rimandato), meter/
> tuner nel processBlock del plugin.
>
> Ipotesi ridotta a due passi, concordati:
> 1. **Estrazione Engine** da `main.cpp`, senza cambiare comportamento.
> 2. **Interfaccia**: wrapper plugin + registro istanze + app desktop estesa.
>    La UI non viene rifatta: si riusa la web app via app desktop.

---

## 1. Architettura di arrivo

Il principio scelto: **una Engine per istanza, una socket per Engine aperta
alla bisogna, un registro per il discovery, nessuna socket condivisa.**

```
                    ┌─ DAW (processo host)
                    │   ├─ istanza 1 → Engine 1 → ControlSocket ─ 127.0.0.1:53112 ─┐
                    │   ├─ istanza 2 → Engine 2 → ControlSocket ─ 127.0.0.1:53119 ─┤
                    │   └─ istanza 3 → Engine 3 → socket spenta (editor chiuso)    │
                    │                                                               │
  registro locale   │        app desktop (una finestra per istanza)                 │
  instances.json ───┼────── server.py (posseduto dal launcher) ──────────────────────┘
  {pid, endpoint,   │            └─ pagine web esistenti (HTTP + SSE su localhost)
   kind, label}     │
                    └─ standalone (lo stesso di oggi) → Engine → socket propria
```

Artefatti finali:

| Artefatto | Stato | Note |
|---|---|---|
| `src/engine/` (libreria) | nuovo | il motore: catena, stato, comandi, dati per-utente |
| `namzero-lite` standalone | esistente, assottigliato | shell device: audio I/O, G-Board, LED, terminale |
| bundle plugin VST3/AU | nuovo | wrapper sottile attorno alla Engine |
| app desktop (launcher) | esistente, esteso | picker istanze, una finestra per istanza, gestore URL |
| `web/server.py` | esistente, adattato | discovery dal registro al posto del percorso fisso |
| `instances.json` | nuovo | registro per-utente, multi-writer, con spazzata dei pid |

Vincoli trasversali:

- **Gate**: i test ctest (26 oggi, non più 20 come scritto in `IPOTESI_PLUGIN.md`
  §6) restano verdi a ogni fase. Le fasi del passo 1 non cambiano comportamento:
  lo standalone su device deve restare indistinguibile.
- **Il protocollo JSON non cambia**: `index.html`/`settings.html` non si
  accorgono di nulla. Cambia solo *chi* ascolta (istanza plugin al posto del
  processo standalone) e *come* lo si trova (registro).
- **Multi-istanza** significa: il codice della Engine non ha stato globale.
  Non significa un motore condiviso che serve N istanze.

---

## 2. Passo 1 — Estrazione Engine

Obiettivo: da `src/main.cpp` (4.9 k righe, `main()` da riga 1379) nasce
`src/engine/`, e `main.cpp` resta la shell del standalone. Le fasi E1–E6 sono
ordinate per dipendenza, ognuna con gate.

### E1 — Nascita di `src/engine/`: stato del preset e costruzione catena

**Cosa si sposta** (solo roba "dati", nessun thread):

- `struct Config` (`main.cpp:286-510`) → `engine/config.h`.
- `load_preset` / `save_preset` (`main.cpp:685-980`) → `engine/preset_io.h`.
- La fabbrica degli slot (`main.cpp:1949-2143`: gate, comp, drive, mod, amp,
  ir, delay, reverb, looper, eq) → `Engine::build_chain(cfg, chain, err)`.
  Le librerie dei tipi esistono già (`src/control/{drive,mod,delay}_types.h`,
  `slot_params.h`): la fabbrica diventa una funzione pura.

**Struttura**: target CMake statico `namzero_engine` (nessuna dipendenza dai
backend audio/MIDI); `namzero-lite` linka engine + backend. Il link
whole-archive di `nam_core` (CMakeLists 111-142) va replicato sul nuovo target.

**Gate**: build su macOS, `ctest` verde, smoke manuale via web UI (suona,
salva, ricarica). Nessun cambiamento visibile.

### E2 — Stato e comandi dentro Engine

Il dispatcher dei comandi è il cuore del passo 1. Oggi:

- `build_state` (`main.cpp:3075`): snapshot JSON dello stato → broadcast.
- `handle_ctl` (`main.cpp:3329-3920`, ~590 righe, 16 comandi: `state`, `ping`,
  `tuner`, `slot`, `reload`, `save_options`, `save`, `rename`, `file`,
  `defaults`, `looper`, `autoengage`, `boost`, `eq`, `set`, `param`).
- I globali `g_midi*`, `g_boost_on`, ... (`main.cpp:1308-1345`): stato
  MIDI/processo. **In un host DAW non sopravvivono a più istanze** (già
  censito in `IPOTESI_PLUGIN.md` §5): diventano membri della Engine.

**Cosa entra in Engine**:

- `Engine::state_snapshot() → std::string` (il JSON di `build_state`).
- `Engine::handle_command(line, Result&)` con:
  - i comandi puri di stato/parametri (`set`, `param`, `boost`, `eq`, `looper`,
    `tuner`, `autoengage`, `state`, `ping`) eseguiti in toto nella Engine;
  - i comandi con effetti-fila (*side-effects*) esterni espulsi: LED G-Board,
    MIDI-out, stampa su stdout. La Engine emette **eventi** in `Result`
    (`preset_changed`, `slot_toggled`, ...) che la shell consuma (standalone:
    `apply_leds` e MIDI-out; plugin: niente).
  - `Result.outcome ∈ {none, reload, switch_preset(file, slot)}`: la Engine
    *non* decide il re-exec. Oggi il cambio preset esce dal loop audio e
    ri-esegue il processo (`execv`, `main.cpp:4880-4951`; Windows: CreateProcess,
    `main.cpp:4884-4922`). La shell interpreta l'esito: standalone → execv come
    oggi; plugin → swap in-process (E6).
- Il thread ctl esistente (`main.cpp:4201-4230`: poll, dispatch, broadcast,
  50 ms) resta *strutturalmente* identico ma gira per-Engine su dati
  per-istanza.

**Nota**: i comandi `save`/`rename`/`file`/`defaults` toccano il filesystem dei
preset — non cambiano, ma diventano chiamate Engine invece di lambda su
globali.

**Gate**: `test/control_socket_test.cpp` esteso con un test di
`handle_command` (stesso JSON in → stesso stato out); ctest verde; smoke web.

### E3 — Dati per-utente dentro Engine

Oggi la cwd-relatività dei percorsi (`config/presets.json`, `models/`,
`irs/`) è risolta *dal launcher per conto del motore* (`packaging/launcher/
namzero-lite-gui.py`, docstring righe 6-21: ricostruisce
`~/.config/namzero` + `~/.local/share/namzero` e avvia il motore con quella
cwd). Un'istanza plugin non ha launcher: gira nel processo della DAW, e il
punto è già censito in `IPOTESI_PLUGIN.md` §2.5 (i percorsi non possono restare
relativi alla cwd).

**Cosa si sposta**: la logica root-dati per-utente + copia config factory
entra in `Engine::data_root()` con **precedenza documentata**:

1. `NAMZERO_ROOT` esplicito (variabile già usata dal launcher per la UI);
2. `./config` nella cwd se esiste (device: systemd, nessuna regressione);
3. root per-utente (`~/.config/namzero` + `~/.local/share/namzero`; su
   Windows `%APPDATA%\namzero` + `%LOCALAPPDATA%\namzero`, come nel launcher),
   con copia factory al primo avvio.

Conseguenza voluta: **standalone e istanze plugin condividono modelli, IR e
preset** (stesso data root): è quello che l'utente si aspetta. Il launcher
smette di dover ricostruire il layout per il motore (lo continua a fare, senza
danno, finché non lo semplifichiamo).

**Gate**: nuovo test su `data_root()` (precedenza e factory-copy); il
standalone su device parte ancora con cwd di sistema senza toccare nulla.

### E4 — Registro istanze + endpoint unico

Ogni Engine iscrive se stessa in un **registro per-utente** che il lato
client (server.py/launcher) legge per trovare le istanze vive:

- **Percorso**: `~/.local/state/namzero/instances.json` (XDG state), su
  Windows `%LOCALAPPDATA%\namzero\state\instances.json` (allineato alle
  posizioni del launcher, `namzero-lite-gui.py:36-48`).
- **Schema**: una riga per istanza:
  `{"pid": N, "endpoint": "tcp:127.0.0.1:53112", "kind": "standalone"|"plugin",
  "label": "...", "started": epoch}`.
- **Scrittura**: atomica (temporaneo + rename, pattern già usato da
  `ControlSocket::listen_loopback` per il file-porta, `control_socket.cpp:143-168`).
- **Lettura**: il *lettore* spazza le righe con pid morti (un host può essere
  ucciso senza distruttori: la spazzatura non si può delegare all'uscita
  pulita). Ritiro proattivo alla distruzione della Engine quando c'è.

- **Endpoint unico**: `listen_loopback` (TCP 127.0.0.1 + porta effimera) diventa
  la via primaria **su tutti i tre OS** — è già implementata e collaudata anche
  su POSIX (`control_socket.cpp:41` lo dice esplicitamente: "Implementato anche
  su POSIX per poterlo collaudare senza Windows"). Il registro archivia
  l'endpoint in forma URI, quindi il client non ha due meccanismi. Il file-porta
  di Windows resta come fallback finché il registro non è visto funzionare; poi
  si ritira (I5). Il device continua ad avere il suo percorso AF_UNIX fisso:
  `server.py` lo usa come fallback se il registro assente (upgrade indolore).

**Gate**: nuovo `test/instances_registry_test.cpp` (iscrizione, doppio
iscrittore, spazzata pid morti, ritiro); ctest verde.

### E5 — Il ciclo audio entra in Engine

Il nucleo del loop (`main.cpp:4820-4858`) è già quasi una `processBlock`:
copia DRY per il tuner → `chain.process` → master gain → rampa mute →
soft-clip → meter. Entra in `Engine::process(float* interleaved, frames)` con
le stesse semantica e contatori (`stats.max_us`, meter → atomici pubblicati
nello snapshot).

Il standalone conserva: apertura device, conversione i32↔float, mappa canali
in/out (questa è I/O *di device*), e chiama `Engine::process`. La Engine non
sa nulla di ALSA/CoreAudio/WASAPI (già vero per `chain`, si mantiene).

**Gate**: i test esistenti di meter/tuner/latenza restano verdi; A/B manuale
suona identico (nessun cambio di ordine DSP).

### E6 — Cambio preset in-process (il punto delicato)

Oggi: cambio slot → uscita dal loop audio → `execv` (`main.cpp:4852`): il
processo *riparte*, quindi non c'è mai un thread audio che attraversa la
ricostruzione. In un host non si può uscire dal `processBlock`. Serve lo swap
in-process, il rischio maggiore già censito (`IPOTESI_PLUGIN.md` §2.2 e §5).

**Progetto**:

- La Engine tiene **due catene** (doppio buffer). Sulla richiesta
  `switch_preset(file, slot)`: thread di controllo carica il nuovo `Config`,
  costruisce la catena B in completo (allocate pure: non è il thread audio),
  la prepara al rate corrente, poi pubblica lo swap.
- Il thread audio legge un puntatore atomico; lo scambio vecchio→nuovo è
  protetto da un **crossfade di ~20-30 ms** (stessa tecnica già usata dal
  bypass degli slot, `chain.h:13-14`: rampa lineare dry/wet). La vecchia
  catena viene distrutta *differito* dal thread di controllo al ciclo dopo
  (mai nel thread audio).
- `Chain::add/clear` allocano (vettore di `unique_ptr`): per questo si
  costruisce una catena *nuova* invece di riciclare quella esistente.
- I parametri non-atomici di Config (es. assegnazioni MIDI, che sono
  *lettura* dal thread MIDI) passano da un riconfigurare-differito: durante
  lo swap i binding vecchi restano validi finché la catena vecchia muore.

**Strategia di adozione**: lo standalone **continua a usare execv** (zero
rischio di regressione sul device), con env/flag `NAMZERO_INPROCESS=1` per
collaudare lo swap in-process *anche* nel standalone su macOS. Il plugin usa
solo la via in-process.

**Gate**: nuovo test DSP `test/engine_swap_test.cpp` (continuità del segnale
attraverso lo swap: niente NaN, niente scatto > soglia, crossfade corretto a
44.1 e 48 kHz); collaudo manuale con `NAMZERO_INPROCESS=1` cambiando slot
dalla web UI durante la riproduzione.

---

## 3. Passo 2 — Interfaccia

Ordine voluto: prima il wrapper gira e fa silenzio in un DAW (I1), poi
comincia a parlare (I2-I3), poi l'app desktop (I4-I5), poi il collaudo con
host severi (I6).

### I1 — Wrapper minimale (spike in DAW)

- Framework: **JUCE 8 + CMake** (come raccomandato in `IPOTESI_PLUGIN.md` §3).
  Un target produce VST3 + AU + standalone; gestisce `setLatencySamples`,
  bypass del host, `ScopedNoDenormals`, state blob.
- Contenuto del spike: pass-through silenzioso + **un solo parametro
  (bypass)**. Nessun legame con la Engine: si verifica solo che il wrapper
  viva in Reaper e passi `auval`.
- **Parametri host: v1 minimale** (solo bypass). La tabella dei ~60-80 ID
  (`IPOTESI_PLUGIN.md` §2.4) è posticipata a una fase successiva, esplicita:
  finché i parametri passano per socket (UI web), l'automazione del host non
  serve a girare il suono; la tabella andrà decisa *una volta* quando si
  attiva, perché cambiarla dopo rompe i progetti salvati.

**Gate**: plugin caricato in Reaper, suona pass-through, `auval` verde.
Licenza JUCE: **da verificare sui termini attuali** prima di distribuire
binari (nota già in `IPOTESI_PLUGIN.md` §3).

### I2 — Engine nel wrapper

- Un'`Engine` per istanza del wrapper. `prepare(rate, max_block)` col rate del
  host (44.1 kHz incluso), `process()` nel audio thread senza allocazioni.
- **Sample rate** (`IPOTESI_PLUGIN.md` §2.3, l'eccezione vera): a 44.1 kHz
  l'IR va ricampionata (oggi `ir_slot` rifiuta le IR non-48k) e il modello NAM
  passa dal `ResamplingContainer` già presente in
  `.nam/Dependencies/AudioDSPTools` (NamSlot espone `expected_sample_rate()`).
  A 88.2/96 kHz: resampler attorno all'intera Engine o per-slot? Decisione
  presa: **per-slot** (IR e NAM), la catena gira nativa.
- **Stato**: `getStateInformation/setStateInformation` = JSON del preset
  (`Config` serializzato) + nome file slot. I percorsi di modelli/IR nel v1
  restano **assoluti** con marcatura "file mancante" nella UI (embedding dei
  file nello stato, stile `.nam` embedded: fase successiva esplicita).
- `setLatencySamples(chain.latency_frames())` a ogni cambiamento catena —
  è il canone dei plugin NAM fatti bene (rischio già in `IPOTESI_PLUGIN.md` §5).

**Gate**: in Reaper un'istanza suona il proprio preset (amp NAM incluso) a
44.1 e 48 kHz; salvato e riaperto il progetto, il suono torna.

### I3 — Socket pigra + registro nel wrapper

- Il listener `ControlSocket` si apre **solo all'apertura dell'editor** e si
  chiude alla chiusura: istanze a riposo costano zero socket e zero thread,
  e `auval` (che istanzia senza editor) non vede mai un listener.
- All'apertura: iscrizione al registro (`kind: "plugin"`, label = indice
  istanza + nome preset corrente). Alla chiusura: ritiro; alla morte violenta
  del host: la spazzata-pid del lettore.
- Il thread ctl esistente gira dentro il wrapper, mai nel audio thread; i
  parametri passano per gli atomic che già esistono.

**Gate**: due istanze in Reaper con editor aperto → due endpoint nel registro,
UI indipendenti; editor chiusi → registro pulito.

### I4 — Bottone "apri editor" + gestore URL

Il plugin non ha GUI propria: il bottone nell'host (JUCE: un pulsante nativo
nel plugin editor) apre l'app desktop via URL scheme `namzero://instance/<id>`:

- macOS: `CFBundleURLTypes` nell'app desktop + `NSWorkspace openURL` dal
  plugin (funziona anche da processo host sandboxato).
- Windows: `HKCU\Software\Classes\namzero` (per-utente, niente admin).
- Linux: entry `.desktop`.

**Gate**: in Reaper, bottone → l'app desktop si apre/riporta in primo piano
sulla finestra dell'istanza giusta.

### I5 — App desktop estesa + `server.py` con discovery

Il launcher esiste già (GTK+WebKit2GTK / pywebview+WebView2 / WKWebView) e
possiede già server.py, log e webview. Estensioni:

- **Picker istanze**: elenco dal registro con spazzata-pid; "namzero-lite"
  (standalone) + ogni istanza plugin con editor aperto. Una finestra per
  istanza (la web app è già multi-client: broadcast e SSE esistono).
- **`server.py`**:
  - `ctl_addr()` (`server.py:40-120`): prima il registro (leggi → spazza
    pid morti → collega all'endpoint scelto), poi il fallback al percorso
    fisso di oggi (device e compatibilità).
  - `?instance=<id>` seleziona il bersaglio; il campo `instance` arriva alla
    pagina ma il protocollo non cambia.
  - **Gating endpoint solo-device**: WiFi (nmcli, `server.py:1615`),
    riavvio service, enumerazione porte MIDI, boot-id: visibili solo quando
    il bersaglio è il device, nascosti per le istanze plugin. TONE3000 e
    gestione file restano (rete/locale, validi per tutti).
  - Il meccanismo Windows file-porta resta come fallback; si ritira quando
    il registro è stabile su tre OS.
- **URL scheme**: il launcher si registra come gestore di `namzero://`.

**Gate**: desktop app su macOS e Windows: picker con standalone + 2 istanze
Reaper, ciascuna con la sua finestra; device (Pi) continua a funzionare
esattamente come oggi (nessun campo nuovo visibile).

### I6 — Collaudo con host veri

- **Reaper** (il più indulgente per debug): cambio preset in-process senza
  glitch a 44.1/48; tre istanze; salvataggio/riapertura progetto.
- **`auval`** (il più severo su latenza e validazione): deve passare pulito
  con editor mai aperto.
- **Logic/GarageBand**: sandbox del host; il bottone URL deve aprire l'app
  desktop; verifica che l'engine non tenti lock/audio-device all'avvio.
- **Windows**: Reaper + WASAPI; verifica ritiro file-porta; installer con il
  bundle plugin (`packaging/windows/`).
- **Multi-istanza e stato**: due istanze con preset diversi; i globali
  spariti (E2) non devono riemergere (test: due istanze, `set` su una, l'altra
  invariata).

---

## 4. Decisioni registrate (riassunto)

| # | Decisione | Motivo |
|---|---|---|
| D1 | Una Engine per istanza, una socket per Engine, socket condivisa **no** | l'host impone l'oggetto per istanza; il multiplexing vero sta nel registro |
| D2 | Socket pigra (apre con l'editor) | istanze a riposo gratuite; `auval` non vede listener |
| D3 | Endpoint TCP loopback effimero su tutti gli OS, URI nel registro | un solo meccanismo; Windows file-porta in fallback poi ritirato |
| D4 | La Engine emette eventi, non tocca hardware | LED/MIDI-out restano della shell standalone |
| D5 | `handle_command` restituisce esiti (reload/switch), non fa execv | la shell decide: execv (standalone) vs swap in-process (plugin) |
| D6 | Parametri host v1 = solo bypass | tabella ID una sola volta, quando serve l'automazione |
| D7 | Data root per-utente dentro Engine, con precedenza NAMZERO_ROOT > cwd > per-utente | il plugin non ha launcher; device e standalone senza regressione |
| D8 | Swap in-process con doppio buffer + crossfade; standalone resta su execv di default | zero regressione sul device; il plugin usa solo la via sicura in host |

## 5. Sequenza, stime e milestone

| Milestone | Fasi | Contenuto verificabile | Stima |
|---|---|---|---|
| M1 | E1–E3 | Engine estratta, comandi/stato/dati per-utente nella libreria; standalone identico | ~1,5-2 sett. |
| M2 | E4–E6 | registro + socket lazy + swap in-process provato nel standalone (`NAMZERO_INPROCESS=1`) | ~1,5-2 sett. |
| M3 | I1–I2 | suona in Reaper da progetto salvato, a 44.1 e 48 | ~1-1,5 sett. |
| M4 | I3–I5 | editor dal bottone, picker istanze, UI web riusata sulle istanze | ~1,5-2 sett. |
| M5 | I6 | collaudo host veri (Reaper/auval/Logic/Windows) | ~1 sett. |

Prima versione funzionante in DAW (M3): **~4-5 settimane** di lavoro
concentrato. Tutto il passo 2 fino al collaudo (M5): **~6-8 settimane**.
Le stime degradano se lo swap in-process (E6) rivela problemi con i modelli
A2 full — è il rischio che giustifica M2 come milestone a sé.

## 6. Rischi principali (in ordine)

1. **E6 swap senza glitch**: il rischio tecnico maggiore. Mitigato dal test
   di continuità dedicato e dal collaudo `NAMZERO_INPROCESS=1` nel standalone
   *prima* di toccare un host.
2. **Latenza dei modelli A2 full**: da misurare (mai fatto). Se interna, va
   dichiarata via `setLatencySamples` (I2) — il canone dei plugin NAM.
3. **`auval` severo**: nessun thread ostinato all'avvio/destruct, nessun
   listener se non a editor aperto (D2 lo rende strutturale).
4. **Licenza JUCE** e termini di distribuzione binari: da verificare prima
   di M3 se l'obiettivo è distribuire.
5. **Windows AF_UNIX/Python**: già neutralizzato dalla scelta D3 (TCP
   loopback ovunque + registro).
6. **Percorsi assoluti nello stato**: il v1 usa percorsi assoluti con
   marcatura "mancante"; l'embedding è fase successiva. Da comunicare bene
   nella UI (il preset che funziona sul Mac può non trovare i file altrove).

## 7. Fuori dal piano (non-obiettivi, per ora)

- UI nativa rifatta da zero (`IPOTESI_PLUGIN.md` §2.6, via costosa scartata).
- Tabella completa parametri host + automazione (D6, fase successiva esplicita).
- Embedding di modelli/IR nello stato del plugin.
- G-Board, bridge BLE e MIDI-out dentro il plugin (restano del device).
- Notarizzazione/packaging distribubile (dopo M5).
- VST3 su Linux (la build Linux della Engine resta, ma i DAW target sono
  macOS e Windows).
