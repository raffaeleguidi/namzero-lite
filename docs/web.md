# Web UI

Pagina locale servita dal Pi (nessuna dipendenza Python) che parla col socket di
controllo del motore.

## Avvio

```bash
python3 web/server.py          # http://<ip-del-pi>:8080
```

Come servizio: `./scripts/install.sh` installa e avvia `namzero-web` (porta 8080).

## Cosa c'è

- **Pedaliera**: gate, comp, filter, drive, mod, amp, IR, delay, riverbero, boost;
  ogni slot ha le manopole dei parametri principali e, dove ha senso, lo stomp.
- **Manopole** (POC, `web/knob.js`): un solo componente per i parametri
  continui — pedaliera, gate, boost. È un potenziometro rotativo
  (corsa 270°, indicatore, arco del valore) disegnato in SVG; si trascina in
  verticale, funziona con le frecce da tastiera, e con **Shift** il passo è
  fine. **La rotella non cambia il valore**: scorre la fila di pedali in
  orizzontale (`web/scroll.js`), così passare sopra una manopola mentre si
  cerca un pedale fuori vista non modifica niente. I parametri in frequenza e
  in tempo (`rate`, `time`, `low_hz`, `high_hz`, `taps`) usano una scala
  **logaritmica**, così metà corsa non finisce sprecata agli estremi. Il valore
  continua a vivere in un `<input type="range">` invisibile: la tastiera,
  l'accessibilità e l'eco di stato del motore funzionano come prima. La pagina
  di prova è `/knob-demo.html`. **L'EQ è l'eccezione** (vedi sotto): resta a
  slider verticali perché un EQ si legge come una curva.
- **Drive**: selettore del tipo (`fuzz`/`klon`/`tubescreamer`) e manopole
  amount, tone, blend, level, mid, low. Non c'è più l'ottava del fuzz: slider e
  toggle Octave sono stati rimossi insieme ai parametri `octave`/`octave_on`.
- **Filter**: card dedicata prima del drive, solo **wah** (il tipo non è più un
  selettore): q, mix, low_hz, high_hz e la manopola **Pos** (posizione del pedale
  di espressione). Non ha un pulsante on/off: mostra `on`/`off`, perché lo
  stato può venire dall'auto-engage dell'espressione o da un tasto MIDI. I
  parametri passano da `param`
  (`key:"q"`, `"mix"`, `"low_hz"`, `"high_hz"`, `"position"`). Default dello
  slot: mix 1, q 3, 350..2200 Hz. I campi `type`/`range` dei preset vecchi non
  sono più letti: un eventuale `type: "whammy"` viene convertito a wah con un
  avviso.
- **Mod**: i cinque tipi (`tremolo`, `univibe`, `flanger`, `phaser`, `chorus`) e la
  **posizione** nella catena (`pre-amplificatore` / `dopo IR`). Cambiare
  posizione invia `set` con `slot:"mod"` e `position`: il motore salva il preset
  e lo ricarica (~300 ms), quindi la UI resta in attesa del nuovo stato.
- **Live bidirezionale**: la pagina riceve lo stato dal motore su
  `GET /api/events` (SSE, Server-Sent Events): il motore manda uno snapshot in
  broadcast quando cambia e la UI lo disegna subito. Le manopole mandano
  `param`, gli switch mandano `set`. Il polling `GET /api/state` ogni 400 ms
  resta come fallback se `EventSource` non è disponibile o cade. Se accendi un
  effetto dal pedale, la UI lo mostra.
- **Accordatore**: voce **Accordatore** nel rack "Opzioni generali"; apre una
  modale grande e centrata (nota gigante, ottava, ago dei cent -50..+50 verde in
  centro, frequenza, riferimento effettivo, confidenza, toggle **Muto**).
  L'analisi è sul segnale **dry** e si aggiorna a 10-20 Hz via SSE. Si chiude
  con la X, il pulsante Chiudi, `Esc` o un clic sullo sfondo; chiudendo, il
  motore spegne l'accordatore e toglie il muto, così non si resta in silenzio.
- **EQ globale**: unità nel rack "Opzioni generali", fra Boost e Auto-engage, con
  cinque **slider verticali** compatti (80 / 250 / 800 / 2.5k / 8k Hz,
  -12..+12 dB, passo 0.5) più il **volume** sulla stessa riga. È l'unica parte
  della UI che non usa le manopole, e per una ragione: un EQ si legge come una
  **curva**, e cinque cursori allineati in verticale si confrontano a colpo
  d'occhio mentre cinque manopole no. Il pulsante on/off manda
  `{"cmd":"eq","on":...}`, ogni cursore manda
  `{"cmd":"eq","band":i,"gain":dB}`: tutto live, senza ricaricare il preset.
  L'EQ è **sempre in catena**, in fondo (dopo riverbero e looper, prima del gain
  master/boost).
- **Input trim**: **cursore verticale a sinistra** delle cinque bande EQ,
  staccato da un divisore e contrassegnato `input` (-24..+24 dB, passo 0.5,
  default **0 dB**, mostrato con il segno). Sta sulla stessa riga per non
  occupare una riga in più. Comando `{"cmd":"eq","input":dB}` con debounce. È
  il volume d'ingresso: agisce **prima** della catena, quindi cambia anche
  quanto spingono drive e amp. Si applica sempre, anche a EQ spento.
- **Volume globale**: **sesto cursore verticale** nella stessa fila delle bande
  EQ, staccato da un divisore (-24..+24 dB, passo 0.5, default **+6 dB**,
  mostrato con il segno). Sta sulla stessa riga e non su una sua: è un livello,
  non una banda, e una riga in meno si sente in altezza. Comando
  `{"cmd":"eq","volume":dB}` con debounce. È il gain di fine catena: si applica
  **sempre**, anche a EQ spento, e si somma al boost. **Salva opzioni** scrive
  `eq.on`, `eq.gains`, `eq.input_db` e `eq.volume_db` in `config/presets.json`,
  così vale per tutti i preset. Il box **Boost**, che contiene una sola
  manopola, è più stretto delle unità piene del rack.
- **Looper**: unità nel rack "Opzioni generali" con stato (`idle`, `rec`,
  `play`, `dub`, `waiting`), barra della lunghezza e i tasti ● ■ ⌫. Il toggle
  compatto **Autostart** (touch ~40 px, mobile compreso) e il campo **Soglia**
  (dBFS, -90..0, default **-42**) comandano l'attesa della prima nota:
  - con **Autostart OFF** ● da fermo registra subito, esattamente come prima;
  - con **Autostart ON**, ● da fermo con loop vuoto mette il looper in **attesa**
    (`waiting` nella UI, `state:"armed"` nello stato JSON) e la registrazione
    parte da sola dal **primo campione del secondo blocco consecutivo** in cui
    l'ingresso dello slot (il segnale che arriva al looper a fine catena) resta
    sopra soglia: un click isolato non innesca niente;
  - un secondo tocco su ● annulla l'attesa; ■ e ⌫ dall'attesa tornano a fermo;
    spegnere Autostart mentre è in attesa fa partire subito la registrazione.
  Comandi: `{"cmd":"looper","action":"toggle|stop|clear"}`,
  `{"cmd":"looper","autostart":bool}` e
  `{"cmd":"looper","threshold_db":dBFS}`. `autostart`, soglia
  (`autostart_threshold_db` nel file) e `max_seconds` vivono in
  `config/presets.json` → blocco `looper` e si persistono con **Salva
  opzioni** (o `s`). Lo stato live espone `looper.autostart`,
  `looper.threshold_db` (e l'alias `looper.autostart_threshold_db`), `state`
  (`armed` = attesa) oltre a `pos`/`len`/`max`/`armed` (quest'ultimo è solo
  l'overdub quantizzato, non l'attesa).
- **Preset**: il titolo nello header è una **combo** con tutti gli slot
  configurati (`[slot]` resta a sinistra). La lista arriva da `GET /api/presets`,
  che legge `config/presets.json` e ignora gli slot vuoti/null. Scegliendo una
  voce la pagina manda `{"cmd":"slot","n":i}`: il motore ricarica il preset e la
  pagina mostra il rotellone. La combo segue lo slot live (`st.slot`), quindi si
  aggiorna anche cambiando preset da tastiera o dal pedale. Non c'è più
  l'input per rinominare: la rinomina resta disponibile solo via comando
  `rename` sul socket.
- **Nuovo / Elimina / Esporta / Importa**: `Nuovo` copia il preset attivo e lo
  inserisce **subito dopo di lui** (`{"cmd":"presets/create"...}` con `from` =
  slot di partenza); il motore ci si sposta sopra. `Elimina` chiude il buco e
  lascia il file come `.bak`. `Esporta` scarica il `.json` del preset
  selezionato, `Importa` lo sovrascrive con il file scelto. Entrambi gli
  endpoint restituiscono `slot` aggiornato, quindi la combo si riallinea senza
  che la pagina debba indovinare l'indice.

  Creare in mezzo **sposta gli slot successivi**: i Program Change della
  G-Board (PC 0-7 = slot 0-7) puntano a un preset diverso finché non si
  riordina da *Impostazioni → Preset*. Era il prezzo di avere la copia accanto
  all'originale invece che in fondo alla lista.
- **Due viste sintetiche** (`stomp.html`, `preset.html`), pensate per suonare
  piu' che per regolare:

  **Stomp** mostra il preset attivo come blocchi, uno per effetto della
  catena: `comp`, `filter`, `drive`, `mod`, `delay`, `reverb` e `boost`.
  Acceso = il colore del pedale nella pedaliera; spento = lo stesso colore
  molto desaturato e scurito (`nzDim()` in `web/views.js`), cosi' si riconosce
  il pedale senza che "spento" illumini lo schermo. Sotto il nome va la
  **variante attiva** (`klon`, `chorus`, `ping-pong`…): lo stato lo dice gia'
  il colore, quindi non si scrive "acceso/spento". Chi non ha varianti (comp,
  filter, reverb, boost) resta senza seconda riga. Toccando un blocco si
  accende/spegne l'effetto, tranne **filter**, che e' solo indicatore (si
  accende con l'auto-engage dell'espressione).

  Nota per chi tocca il CSS: **niente `transition`** su `background-color` e
  `color` di `.blocco`. In WKWebView una transizione su un elemento che cambia
  classe dopo il primo disegno non avanza: il blocco resta per sempre coi
  colori iniziali (sfondo pagina, testo chiaro) e il computed style non si
  aggiorna nemmeno forzando un reflow. Verificato campionando i pixel dello
  screenshot, dopo aver visto i blocchi "sparire".

  **Preset** mostra tutti gli slot come blocchi con numero e nome: quello in
  onda e' riempito d'accento, gli altri restano neutri. Il numero e' quello dei
  Program Change della G-Board (PC 0-7 = slot 0-7). Scegliendo un blocco si
  cambia preset e si passa alla stomp, cosi' il flusso "scelgo il preset per
  questa canzone -> guardo cosa e' acceso" e' due click.

  Le tre viste si raggiungono fra loro: dalla pedaliera (Preset, Stomp), dalla
  stomp (Preset, Edit) e dalla lista (Stomp, Edit).

  Nella pedaliera **Nuovo / Elimina / Esporta / Importa** stanno nel menu **⋯**
  accanto alla combo: su schermi stretti i quattro pulsanti non ci stavano
  sulla riga. Il menu e' `position:fixed` e si posiziona al momento
  dell'apertura (dentro l'header lo avrebbe tagliato `overflow:hidden`); si
  chiude con un click fuori, con Esc e quando la finestra di scelta file
  ritorna. L'esito dei comandi compare sul **⋯** perche' il menu si chiude. I metadati condivisi
  (nomi e colori dei blocchi) stanno in `web/views.js`, il ponte live in
  `web/live.js`: nessuna delle due pagine duplica `SLOTS` o il codice SSE.
- **Salva preset**: scrive tutto lo stato live nel preset corrente.
- **Upload**: modelli NAM in `models/`, IR in `irs/` (il file va poi associato
  allo slot nel preset: selezione da slot in arrivo).

## Header e layout mobile

Sopra i **720 px** lo header mostra tutto su una riga: titolo, `[slot]` + combo
preset, undo, Salva, settings.

Sotto i 720 px lo header resta compatto su una riga: titolo, `[slot]` + combo
(la combo si restringe, `max-width:45vw`) e un pulsante **hamburger** a destra.
Undo, Salva e settings si spostano in un menu a tendina (`#actions`, che si apre
con la classe `.open`): si chiude cliccando fuori, con `Esc`, dopo un'azione o
quando la finestra torna larga. Sono gli stessi elementi con gli stessi handler.

Sempre sotto i 720 px:

- i campi numerici e le select passano a `font-size:16px`, così iOS non fa zoom
  al focus;
- i pulsanti on/off e i comandi del looper hanno un touch target di ~40-44 px;
- il rack impila le unità a larghezza piena e gli slider EQ restano toccabili
  (bande più larghe, thumb da 20 px);
- i pedali restano in una fila scrollabile **dentro `main`**: la pagina non
  scorre in orizzontale (`html, body { overflow-x:clip }`, che a differenza di
  `hidden` non rompe l'header sticky);
- header, rack e fondo usano `env(safe-area-inset-*)` con `viewport-fit=cover`,
  quindi la UI non finisce sotto notch/home indicator.

## Impostazioni: tab

`settings.html` divide i pannelli in **cinque tab**, con una tab bar
orizzontale subito sotto l'header:

- **Modelli & IR / TONE3000**: interruttore **Run A2 Full** (spento di default:
  fa girare il modello full invece del lite, ignorando lo `slim` del preset;
  sconsigliato su Pi Zero 2W e 3B), upload NAM, upload IR, **liste dei file
  caricati** con scrollbar e pulsante di eliminazione (✕), e sezione TONE3000
  (stato, **Scegli ampli**, **Scegli IR**, **Disconnetti**). Eliminare un file
  citato da qualche preset chiede una seconda conferma che dice quali: il
  motore non si ferma (slot in bypass) ma quei preset cambiano suono;
- **Interfaccia audio**: device, PCM manuale, buffer, periodi, ingresso, canale
  di uscita, **Applica** e stato del motore;
- **WiFi**: reti conosciute e access point di fallback (SSID, password, stato).
  **Nascosta in modalità desktop**: su un laptop non c'è un access point da
  gestire. La UI chiede `GET /api/mode` e nasconde tab e pannello quando la
  risposta è `{"mode":"desktop"}`; se l'endpoint non risponde il tab resta
  visibile (non nascondere nulla per un errore è l'errore meno dannoso).
- **Accordatore**: riferimento A4, transpose e riferimento effettivo.
- **MIDI**: dispositivi visti dal sistema, mappatura dei CC, pedaliera.

### Tab MIDI

Tre sezioni, più il salvataggio:

- **Dispositivi collegati**: ingressi e uscite elencati dal sistema, più le
  caselle per scegliere quali ingressi aprire (`config.devices`) e un campo per
  scrivere nomi a mano. L'elenco arriva dal **motore** (`--list-midi-devices`),
  non da un comando di sistema: è l'unico che enumera le porte allo stesso modo
  in cui poi le apre, quindi su Linux mostra `hw:XTONE` e su macOS
  `iCON G_Boar V1.03`. La casella si segna anche quando il nome configurato è
  solo un prefisso di quello elencato (`"iCON G_Boar"` → `"iCON G_Boar V1.03"`),
  che è la stessa regola con cui il motore risolve il nome.
- **Mappatura**: due blocchi, «Slot e blocchi» (gate, comp, filter, drive, mod,
  amp, ir, delay, reverb) ed «Effetti singoli» (i tipi di mod, drive, delay e il
  boost). La riga `filter` è l'unica facoltativa per natura: il wah funziona
  già con l'auto-engage, un CC assegnato gli dà anche un on/off da tasto.
  Ogni riga è una sola cosa: **canale**, **tipo** (CC o PC) e **numero**, in
  colonne allineate. Numero vuoto = non mappato. Un pulsante **Learn** per riga.
  La colonna **Note send** è la nota MIDI (0…7) che accende il LED della
  pedaliera per quello slot; i tasti mod/drive/boost hanno già il loro.
  Il tab è a due colonne sopra i 900px (la tabella a sinistra, gli altri blocchi
  impilati a destra) e a colonna singola sotto: la tabella ha bisogno di ~650px
  per stare su una riga, e a tutta larghezza non lasciava spazio a nessun altro
  blocco.
  Non c'è una sezione per la pedaliera: i LED e i preset via Program Change sono
  assunzioni del motore (vedi [docs/midi.md](midi.md)).
- **Espressione e parametri avanzati**: `expression`, `wah_autoengage`, `looper`,
  `ble`, guadagno del boost.

**MIDI learn** non è un'API a parte: quando si preme Learn la pagina ricorda il
valore corrente di `midi_last.seq` da `GET /api/state` e interroga ogni 150 ms
per al massimo 10 secondi; al primo evento con `seq` maggiore prende il numero
di CC e lo scrive nel campo. `midi_last` contiene l'ultimo CC ricevuto dal
motore **prima** di qualsiasi filtro, quindi si può imparare anche un CC che non
è ancora assegnato a nulla. Il contatore `seq` esiste perché due pressioni dello
stesso CC devono essere distinguibili: senza, la pagina non saprebbe che è
arrivato un evento nuovo.

La validazione avviene prima dell'invio (CC in {−1} ∪ [0,127], canali 1..16, dB
−24..24): un valore fuori intervallo blocca il salvataggio con un messaggio sul
campo, invece di essere scritto e poi ignorato dal motore. Anche il server
rivalida e risponde 400, quindi la stessa protezione vale per un `curl`.

Il salvataggio fonde il patch nel `midi.json` esistente, non lo sostituisce:
quello che la pagina non mostra (`expression`, `wah_autoengage`, `looper`, `ble`)
resta com'è. Prima di scrivere lascia un backup in `midi.json.bak`. Dopo il
salvataggio chiede al motore un reload (re-exec): se il motore non risponde la
config è comunque salvata e la pagina lo dice ("Salvato, ma il motore non ha
ricaricato: …") invece di far credere che sia applicata.

La tab bar è sticky e su mobile scorre in orizzontale (le voci non vanno a capo;
la tab attiva viene portata in vista). Un solo pannello è visibile alla volta:
gli altri sono `hidden` ma restano nel DOM con gli stessi id, quindi il JS di
audio/wifi/tuner/upload/TONE3000 non cambia e le fetch partono comunque al
caricamento della pagina (un pannello nascosto non blocca nulla).

L'ultima tab scelta è ricordata in `localStorage` (`namzero-settings-tab`) e si
può aprire un pannello direttamente dal link: `#tab=models`, `#tab=audio`,
`#tab=wifi`, `#tab=tuner`, `#tab=midi`. Le tab hanno i ruoli ARIA (`tablist`/`tab`/
`tabpanel`) e si cambiano anche con le frecce sinistra/destra quando hanno il
focus.

## Versione nel titolo della pagina

Il titolo di ogni pagina riporta la versione (`namzero-lite v0.1.26`,
`namzero-lite · impostazioni v0.1.26`), presa da `/api/ping` da `web/ui.js`.

Stessa logica del titolo della finestra: il numero è quello della build che sta
rispondendo, non uno scritto nell'HTML, così una copia di sviluppo e quella
installata si distinguono a colpo d'occhio. Se il ping non risponde il titolo
resta quello originale, senza numero inventato.

## Misuratore di uscita

Nell'header della pedaliera c'è un meter in dBFS (-60..0):

- la **barra** è l'RMS dell'ultimo blocco: quanto sta uscendo adesso;
- la **tacca bianca** è il picco recente, con decadimento di **7 dB/s**: da
  fondo scala a fondo del meter servono ~8 s, quindi un picco resta leggibile
  almeno 3 s anche se partiva da un livello basso;
- il **numero** è il picco, non il livello: quello istantaneo oscilla troppo per
  essere un riferimento.

Il colore è un allarme, non decorazione: la barra resta ciano fino a −9 dBFS
(il segnale è sano), diventa **gialla** tra −9 e −3, **rossa** solo negli ultimi
3 dB dal fondo scala. Prima era un gradiente sempre visibile con la punta rossa
anche a −50 dBFS, e il colore non significava nulla. Il colore lo decide il
**picco**, non il livello: è il picco che dice se un preset è troppo caldo, e
resta acceso abbastanza da essere letto.

Serve a uniformare i livelli fra i preset: si guarda la tacca a parità di
pennata, non l'udito. Il peak decade invece di restare appiccicato al massimo
storico, così riflette la pennata appena data e non quella di dieci minuti fa.

I valori arrivano in `/api/state` come `meter.level_db` e `meter.peak_db`, nello
stesso snapshot SSE degli altri parametri. Sono arrotondati al dB: senza
arrotondamento lo snapshot cambierebbe a ogni blocco e il broadcast partirebbe
20 volte al secondo con tutto lo stato dentro.

Implementazione in `src/dsp/meter.h` (header-only, testato da `test/meter_test.cpp`).

## Accordatore

La voce **Accordatore** sta nel rack "Opzioni generali" (accanto a **Salva
opzioni**). La modale occupa quasi tutto lo schermo anche su iPhone verticale:
overlay scuro, nota gigante con ottava, ago dei cent fra -50 e +50 che diventa
verde entro ±5 cent, frequenza in Hz, riferimento effettivo e confidenza.

- **Sorgente**: il motore copia l'input **prima** della catena in un ring buffer
  lock-free; un thread dedicato analizza finestre da 4096 campioni (85 ms a
  48 kHz) ~15 volte al secondo con una YIN. Prima della decimazione x4 c'è un
  filtro anti-alias FIR (63 tap, taglio ~3,6 kHz a 48 kHz): senza, le armoniche
  dei cantini fra 6 e 12 kHz si ripiegavano nella banda e la CMNDF perdeva la
  nota o la spostava. Il segnale processato (drive, delay, riverbero...) non
  entra mai nell'analisi.
- **Accuratezza cantini e gate**: su Si3 (246,94 Hz) e Mi4 (329,63 Hz) con
  attacco, decadimento e armoniche realistici la lettura resta entro pochi cent
  per tutta la durata del decay; `tuner_test` verifica almeno il 90% di 1,5 s.
  Il gate RMS è **adattivo** con pavimento a circa -70 dBFS (prima era fisso a
  -56 dBFS): la coda debole dei cantini non sparisce più appena scende sotto
  la vecchia soglia. Il rumore di fondo stimato alza la soglia solo piano e
  solo finché resta sotto -54 dBFS; un ronzio stabile a basso livello viene
  quindi imparato e scartato dopo qualche secondo, invece di restare come nota
  fantasma.
- **Hold**: quando la confidenza scende (corda che si spegne o rumore) la nota
  e l'ago restano per **~600 ms** con la confidenza in fade, poi la UI torna a
  "—". Una nuova nota forte (confidenza ≥0,90) sostituisce subito la
  precedente; una più debole deve confermarsi per due analisi (~130 ms). Così
  non si vede la corda vecchia quando se ne suona un'altra. Spegnendo
  l'accordatore l'hold viene azzerato, quindi riaccendendolo in silenzio non
  ricompare l'ultima nota.
- **Aggiornamento**: gli eventi SSE arrivano dal broadcast del motore. La
  lettura viene pubblicata solo se cambia oltre una piccola isteresi (0.02% di
  frequenza, 5% di confidenza), quindi niente spam: al massimo ~15-20 eventi/s.
- **Muto**: `{"cmd":"tuner","mute":true}` porta l'uscita a zero con una rampa
  breve (~4 ms); l'analisi resta sul dry e continua a funzionare. Senza muto
  l'accordatore non cambia il suono. `on` e `mute` non sono persistiti: il
  motore riparte spento e non muto.
- **Riferimento e transpose**: si impostano in `settings.html` (o via comando
  `tuner`) e si persistono in `config/presets.json` → blocco `tuner`. Il
  riferimento effettivo è `reference_hz * 2^(transpose/12)`; il transpose cambia
  **solo la lettura**, non il suono. Per chi suona un semitono sotto:
  `transpose: -1` con riferimento 440 **oppure** `reference_hz: 415.3`: in
  entrambi i casi un La reale a 415.3 Hz viene letto **A4 0 cent**. Con
  `transpose: -1` un La a 440 Hz viene invece letto **A#4 0 cent**.
- **Gamma**: il riferimento accetta 415.0..450.0 Hz (default 440, passo 0.1).
  La specifica indicava 430..450, ma 415.3 Hz deve essere utilizzabile per
  l'esempio del semitono sotto, quindi il limite inferiore è 415.0. I valori
  fuori intervallo sono clampati.
- **CPU**: misurata sul Pi Zero 2W con `./build/tuner_bench` (2000 analisi su
  G3 e su Mi4, entrambi con armoniche): **~0,90 ms per analisi**, cioè **~1,3%
  di un core a 15 Hz** (~1,8% a 20 Hz). Il filtro anti-alias costa poco perché
  si calcolano solo le uscite decimate e l'accumulo è in float (vettorizzato
  NEON); la YIN in float è più veloce della versione precedente in double,
  quindi il totale non è peggiorato (prima: ~1,02 ms, ~1,5%). In silenzio il
  gate RMS esce prima della YIN, quindi il costo è ancora minore. La misura si
  rifà con
  `./scripts/cross-build.sh && scp build-arm64/tuner_bench pi@…:/tmp/ && /tmp/tuner_bench`.
- **Impostazioni**: `settings.html` ha i campi "Riferimento A4 (Hz)" e
  "Transpose (semitoni)" con il riferimento effettivo calcolato live. Il
  pulsante **Salva accordatore** manda prima `tuner` (live) e poi
  `save_options` (persistenza); anche il cambio campo (blur/Invio) salva. La
  voce **Salva opzioni** della pedaliera persiste gli stessi valori.

## Interfaccia audio

La sezione **Interfaccia audio** di `settings.html` e' l'ultimo pezzo di sistema
configurabile senza ricompilare: device ALSA, buffer, periodi, canale d'ingresso,
canale di uscita e pulsante **Applica**.

- **Device**: select popolata da `GET /api/audio/devices`, che parsa `aplay -l`
  (card, device, nome, id) e mostra per ogni card sia `hw:...` sia
  `plughw:...`. `default` e' sempre in testa (anche se `aplay -l` non elenca
  nulla); il campo **PCM manuale** accetta qualunque nome ALSA (per esempio
  `hw:CARD=XTONE,DEV=0`) e, se compilato, prevale sul select. Il valore
  selezionato riflette la config corrente: se il device configurato non compare
  in `aplay -l` viene aggiunto come voce "(configurato)".
- **Buffer / periodi**: 16..2048 frame e 2..8 periodi. Fuori range il POST
  risponde 400 e la UI non salva. Il motore fa comunque clamp all'avvio.
- **Frequenza**: mostrata fissa a **48000 Hz**. Non e' configurabile: NAM, IR,
  delay e accordatore assumono 48 kHz. Per un device che accetta solo 44.1 kHz
  si sceglie `plughw:CARD,DEV`: ALSA converte, il motore resta a 48 kHz.
- **Ingresso**: canale della capture usato dalla catena, 0 = L, 1 = R. AlsaIo
  apre sempre 2 canali; il loop audio prende il canale scelto e lo duplica su
  L/R. Per interfacce con piu' di 2 canali serve un nome/plugin ALSA che ne
  esponga 2.
- **Uscita**: canale di playback, 0 = **Stereo L/R** (invariato), 1 = mono sul
  **Canale 1**, 2 = mono sul **Canale 2**. Con 1/2 il loop fa il mix
  `(L+R)/2`, lo scrive sul canale scelto e azzera l'altro: utile per ampli o
  monitor mono. Default 0.
- **Stato**: la riga in cima mostra il device **realmente aperto**, rate,
  buffer/periodi, ingresso e uscita. Se il configurato non si apre ma parte un
  fallback mostra `FALLBACK`; se nessun device si apre mostra l'errore in rosso.

#### Come raggiungere la web dall'AP

- `http://namzero-lite:8080` — funziona se `install.sh` ha creato il drop-in
  `/etc/NetworkManager/dnsmasq-shared.d/namzero-lite.conf` (`address=/namzero-lite/10.42.0.1`):
  i client dell'AP usano il DNS dell'AP e risolvono il nome;
- `http://namzero-lite.local:8080` — mDNS (iPhone/macOS; Android dipende);
- `http://10.42.0.1:8080` — IP dell'AP, sempre valido.

### Misurare le performance durante il test AP

`scripts/measure_ap.py` campiona %CPU del motore, load, temperatura, stato
WiFi (STA/AP, SSID, client AP) e legge xrun/max blocco dal log del motore.
Nessun sudo, nessuna modifica alla rete.

Prima di uscire (l'AP partirà da solo fuori casa):

```bash
cd ~/namzero-lite
nohup python3 scripts/measure_ap.py --seconds 1800 >/tmp/ap-bench.txt 2>&1 &
```

Al rientro: `cat /tmp/ap-bench.txt` (riepilogo: CPU media/max, xrun nel
periodo, max blocco, modi WiFi visti, verdetto). Opzioni: `--log /tmp/engine.log`
se il motore gira a mano, `--interval`, `--out`.

Se il Pi viene spento/riacceso fuori casa, avvia la misura con un oneshot:

```ini
# /etc/systemd/system/namzero-apbench.service
[Unit]
Description=AP bench
After=network.target namzero-lite.service
[Service]
Type=oneshot
ExecStart=/usr/bin/python3 /home/pi/namzero-lite/scripts/measure_ap.py --seconds 1800 --out /home/pi/ap-bench.txt
[Install]
WantedBy=multi-user.target
```

`sudo systemctl enable --now namzero-apbench` (poi `disable` quando non serve).

## API

`GET /api/audio` restituisce la config salvata e lo stato del motore:

```json
{
  "ok": true,
  "device": "hw:XTONE",
  "buffer": 64,
  "periods": 3,
  "input": 0,
  "output": 0,
  "rate": 48000,
  "inputs": [{"index": 0, "label": "Canale 1 (L)"},
             {"index": 1, "label": "Canale 2 (R)"}],
  "outputs": [{"index": 0, "label": "Stereo L/R"},
              {"index": 1, "label": "Canale 1"},
              {"index": 2, "label": "Canale 2"}],
  "status": {"config_device": "hw:XTONE", "device": "hw:XTONE",
             "open": true, "fallback": false, "rate": 48000,
             "buffer": 64, "periods": 3, "input": 0, "output": 0,
             "outputs": [{"index": 0, "label": "Stereo L/R"},
                         {"index": 1, "label": "Canale 1"},
                         {"index": 2, "label": "Canale 2"}],
             "error": "", "boot_id": 123456789}
}
```

`status` e' il blocco `audio` di `/api/state`; `boot_id` cambia a ogni re-exec
(il PID no) e serve alla UI per capire quando il motore e' davvero rinato.

`GET /api/audio/devices` restituisce:

```json
{"devices": [
  {"card": null, "device": null, "name": "PCM di sistema (ALSA default)",
   "id": "default", "pcm": "default", "plughw": "default",
   "label": "default — PCM di sistema"},
  {"card": 1, "device": 0, "name": "USB Audio", "id": "XTONE",
   "pcm": "hw:XTONE", "plughw": "plughw:XTONE",
   "label": "XTONE — USB Audio (card 1, device 0)"}
], "error": ""}
```

Il parsing e' testuale su `aplay -l` (regex sulle righe `card N: ID [Nome],
device M: ...`): niente `grep` fragili, le righe `Subdevices` vengono ignorate.
Se `aplay` manca o fallisce si restituisce comunque `default` e il campo
`error`.

`POST /api/audio` accetta `{"device": "...", "buffer": 64, "periods": 3,
"input": 0, "output": 0}`:

1. valida (device non vuoto, senza spazi/controlli su Linux e senza controlli
   su macOS, dove i nomi dei device hanno spazi; max 128 caratteri; buffer
   16..2048; periods 2..8; input 0..1; output 0..2) e risponde **400** con
   `{"error": "..."}` se qualcosa non va;
2. salva **solo** il blocco `audio` in `config/presets.json`, in modo atomico
   (file temporaneo + `os.replace`) e con backup `config/presets.json.bak`; le
   altre chiavi restano intatte;
3. manda `{"cmd":"reload"}` al motore e aspetta fino a ~8 s che lo stato
   riporti la nuova config con un `boot_id` diverso. Risponde 200 con
   `{"ok":true,"audio":{...},"reloaded":true|false,"status":{...},"warning":"..."}`.
   Se il motore non risponde, la config resta salvata e verra' applicata al
   prossimo avvio.

La UI mostra il **rotellone** durante il reload e lo toglie quando
`/api/state` riporta `audio.config_device` uguale al device scelto (o allo
scadere del timeout), poi mostra esito, fallback o errore.

### Fallback e modalita' offline

All'apertura il motore prova il device configurato, poi `default`, poi
`hw:XTONE` (doppioni saltati), con log esplicito su stderr/journal. Se uno dei
successivi si apre si suona lo stesso e lo stato segnala `fallback: true`.

Se **nessuno** si apre il motore non esce: resta attivo **senza audio** con il
socket di controllo e la web UI funzionanti, `/api/state` riporta
`audio.open: false` e `audio.error`, e da Impostazioni si corregge il device e
si preme **Applica** (che fa re-exec e riprova). Questo evita il crash loop di
systemd (`Restart=on-failure`) con un device sbagliato.

## Eventi SSE (`GET /api/events`)

`web/server.py` espone `GET /api/events` come `text/event-stream`. Per ogni
client apre una connessione persistente al socket di controllo del motore e
inoltra ogni riga di stato come:

```
data: {"slot":0,"tuner":{"on":true,"note":"A4",...},...}

```

Il flusso è pensato per la UI: `EventSource` è il canale principale, il polling
`/api/state` ogni 400 ms resta come fallback.

- **Heartbeat**: un commento `: heartbeat` ogni ~15 s tiene viva la connessione
  attraverso proxy e NAT. Verso il motore parte invece `{"cmd":"ping"}` ogni
  ~4 s: il motore chiude i client che non mandano comandi da ~10 s, e il ping
  evita che una connessione SSE venga scartata.
- **Re-exec del motore**: il bridge SSE resta aperto e si riconnette da solo
  alla socket ctl quando il motore rinasce (cambio preset, ~0,3-1 s): la UI non
  vede una disconnessione e il rotellone copre la pausa. Il browser riconnette
  comunque da solo se cade il web server (`retry: 1500`).
- **Chiusura**: se il client chiude, `read` sul socket HTTP torna 0 e il thread
  termina subito; nessun client appeso.
- **Uso da terminale**: `curl -N http://127.0.0.1:8080/api/events` stampa gli
  eventi in tempo reale (Ctrl-C per uscire).

## Tema scuro e combo `<select>`

La UI è scura (sfondo `#15171c`). Le tendine mostravano testo bianco su sfondo
bianco in WebKitGTK: il popup di un `<select>` **non è HTML**, lo disegna GTK
con il widget nativo del tema di sistema, quindi le regole CSS su `option` non
lo raggiungono (servono solo in un browser).

Due meccanismi, applicati entrambi:

1. `color-scheme: dark` su `:root` in entrambe le pagine: è il segnale
   standard che fa usare a WebKit la variante scura dei controlli di form;
2. `gtk-application-prefer-dark-theme = True` nel launcher: agisce su **tutti**
   i widget GTK, popup compreso, indipendentemente dal CSS e dal tema scelto
   dall'utente sul desktop.

In più `select { -webkit-appearance: none }` con una freccia disegnata in CSS:
la parte chiusa del controllo è HTML e quindi resta coerente col tema scuro
anche se il tema di sistema è chiaro.

## TONE3000: client_id e redirect_uri

### Tre ricerche: amp head, amp & cab, IR

*Impostazioni → TONE3000* ha tre pulsanti, ognuno un link a
`/t3k/start?gear=...`, che restringe il catalogo TONE3000 al tipo giusto:

| Pulsante | `gear` | `gears` inviato | `format` |
|---|---|---|---|
| Scegli amp head | `head` | `amp` | `nam` |
| Scegli amp & cab | `ampcab` | `amp-cab` | `nam` |
| Scegli IR | `ir` | `ir` | — (le IR sono `.wav`) |

I valori di `gears` sono quelli del catalogo TONE3000; `gear` nell'URL usa nomi
espliciti perche' "head" e "ampcab" si leggono meglio di "amp"/"amp-cab".

Il flusso e' OAuth con PKCE e redirect a `/t3k/callback`, che riporta su
`/t3k.html?tone_id=...` con il tono scelto. Il `redirect_uri` deve essere
registrato sull'applicazione TONE3000 (vedi sotto).

### La sessione si conserva fino alla scadenza

I token stanno in `config/tone3000.json` (permessi `0600`) e sopravvivono ai
riavvii della macchina e del motore: non serve rifare il login a ogni avvio.

L'access token scade (un'ora), il **refresh token** no: `t3k_token()` lo rinnova
da solo 60 secondi prima della scadenza e salva il nuovo valore. Con la
rotazione dei refresh token, due richieste simultanee potrebbero invalidarsi a
vicenda: il rinnovo è serializzato da un lock e rilegge il file dentro la
sezione critica.

Casi di errore, distinti apposta:

| Risposta del rinnovo | Cosa succede |
|---|---|
| `invalid_grant` / `invalid_client` (400/401) | sessione finita: i token vengono cancellati e la UI torna "non collegato", così il codice viene richiesto di nuovo |
| errore 5xx o rete assente | guasto temporaneo: i token restano, si riprova alla chiamata successiva |

`GET /api/t3k/status` riporta `connected` (c'è una sessione riutilizzabile),
`can_refresh`, `expires_at` e `expires_in`.

### Il client_id non e' un dato dell'utente

`client_id` e' la **publishable key della tua applicazione** registrata su
TONE3000 (sito → impostazioni account → API keys). Non e' un username e non si
puo' ricavare al login: TONE3000 deve conoscere l'app *prima* di autenticare
l'utente. Non esiste una registrazione dinamica: gli endpoint standard
(`/api/v1/oauth/register`, `/.well-known/oauth-authorization-server`)
rispondono 404.

Va quindi creato **una volta**, per te o per chi distribuisce il pacchetto.
Il pacchetto include il client_id dell'applicazione registrata per namzero-lite:
e' una *publishable key*, pensata per essere distribuita, e non e' un segreto
(i token di accesso invece sì, e stanno solo in `config/tone3000.json` con
permessi `0600`). Non si imposta dalla UI: chi vuole usare una propria
applicazione lo cambia in `config/tone3000.json`.

Le installazioni precedenti hanno ancora il segnaposto
`t3k_pub_ESEMPIO-SOSTITUISCI`: `tone3000.json` e' un conffile, quindi dpkg non
lo sostituisce. Il postinst migra `/etc/namzero`, il launcher migra la config
per-utente. In entrambi i casi si tocca **solo** il segnaposto: una key diversa
non viene mai sovrascritta.

Si imposta da *Impostazioni → TONE3000 → client_id* (o a mano in
`config/tone3000.json`). Se il valore e' ancora il segnaposto, `/t3k/start`
mostra una pagina di configurazione invece di rimandare a TONE3000 e farti
leggere un errore incomprensibile. `GET /api/t3k/status` riporta `configured`,
`problem`, `client_id` e il `redirect_uri` da registrare.

### redirect_uri



Il flusso è OAuth con PKCE: `GET /t3k/start` rimanda il browser a TONE3000, che
autentica e poi reindirizza a `/t3k/callback`. TONE3000 **valida** il
`redirect_uri` contro quello registrato sull'applicazione: deve combaciare al
carattere, altrimenti il login si blocca con un errore di redirect.

Dedurre l'host dalla richiesta non basta: la WebView carica
`http://127.0.0.1:8080`, ma se l'app su TONE3000 è registrata con
`http://localhost:8080/...` (o con l'IP del Pi) i valori non combaciano e il
login fallisce anche se tutto il resto è corretto.

Per questo il valore è fissabile, in ordine di precedenza:

1. variabile d'ambiente `NAMZERO_T3K_REDIRECT`;
2. campo `redirect_uri` in `config/tone3000.json`;
3. calcolato dall'host della richiesta (comportamento storico).

Esempio: se sull'app TONE3000 avete registrato
`http://localhost:8080/t3k/callback`, mettete in `config/tone3000.json`:

```json
{
  "client_id": "t3k_pub_...",
  "redirect_uri": "http://localhost:8080/t3k/callback",
  "tokens": null
}
```

`GET /api/t3k/status` riporta il `redirect_uri` **effettivamente usato**
(campo `redirect_uri`) e se viene da un override (`redirect_override`): è il
valore da copiare nella configurazione dell'app su TONE3000.

```bash
curl -s http://127.0.0.1:8080/api/t3k/status | python3 -m json.tool
```

## Versione (`GET /api/ping`)

`/api/ping` riporta il nome, la **versione** del pacchetto, il PID e la root
dati:

```bash
curl -s http://127.0.0.1:8080/api/ping
{"app":"namzero-lite","version":"0.1.18","pid":6669,"root":"/home/raffaele/.local/share/namzero"}
```

Serve a distinguere una copia di sviluppo da quella installata anche senza
finestra (sul Pi, o via SSH): prima erano indistinguibili. La versione viene
letta da `VERSION` accanto all'applicazione — lo stesso file da cui il launcher
prende il numero nel titolo, così le due non possono divergere. Se il file manca
il campo è vuoto, non inventato.

La pagina delle impostazioni mostra la stessa versione in alto a destra, presa
dal ping della build che sta rispondendo.

## Modalità dell'installazione (`GET /api/mode`)

Restituisce `{"mode":"desktop"}` o `{"mode":"service"}`, letto da
`/var/lib/namzero/install-mode` (lo scrive il postinst). In assenza del file si
risponde `service`, che è il comportamento storico.

La UI lo usa per nascondere il tab WiFi in modalità desktop: su un laptop non
c'è un access point da gestire. Se l'endpoint non risponde il tab resta
visibile.

## Reti WiFi e AP di fallback

La config viva è `config/wifi.json` (fonte di verità, `deploy.sh` non la
sovrascrive):

```json
{
  "networks": [
    {"ssid": "Casa", "password": "…", "priority": 2}
  ],
  "ap": {
    "enabled": true,
    "ssid": "namzero-lite",
    "password": "namzero-lite"
  }
}
```

Il servizio `namzero-wifi` (root, installato da `install.sh`) gestisce `wlan0`
con NetworkManager. Se manca solo la unit:

```bash
sudo cp systemd/namzero-wifi.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now namzero-wifi
```

- **Avvio**: se non c'è già una STA attiva, prova le reti note in ordine di
  priorità per **~10 s** (scan + `nmcli connection up`, creando la connessione
  se manca).
- **AP di fallback**: se nessuna rete nota è raggiungibile e `ap.enabled` è
  `true`, chiude la STA e avvia un hotspot **WPA2** su `wlan0` (profilo NM
  `namzero-lite-ap`, `ipv4.method shared`: DHCP e instradamento li gestisce
  NetworkManager, che per il DHCP usa `dnsmasq-base`, già presente su
  Raspberry Pi OS). L'IP dell'AP è di solito `10.42.0.1`; la web resta su
  `0.0.0.0:8080` e lo script verifica una GET su `127.0.0.1` e sull'IP
  dell'AP.
- **Ritorno in STA**: in AP riscansiona ogni **~50 s**. Appena una rete nota è
  visibile, chiude l'AP e si collega; se il collegamento fallisce riapre l'AP.
- **Perdita della STA**: prova a ricollegarsi; dopo **due controlli** senza
  link e senza reti note (isteresi, ~30-60 s) torna all'AP.
- **Una sola radio**: AP e STA non sono mai attivi insieme. La STA viene
  chiusa prima di avviare l'AP e l'AP prima di tornare in STA.
- **STA già attiva**: se c'è già una connessione (anche una rete non in
  elenco, per esempio una connessione netplan), il servizio la lascia stare.
  L'AP parte solo quando non c'è più link: così non butta giù una connessione
  funzionante (e l'SSH).
- **Credenziali AP**: SSID e password si modificano da Impostazioni. La
  password deve avere **8-63 caratteri** (WPA2) e la UI rifiuta valori più
  corti quando l'AP è abilitato. Default documentato: SSID `namzero-lite`,
  password `namzero-lite`; **cambiarla**. Le modifiche vengono rilevate entro
  ~50 s e, se l'AP è attivo, lo script lo riavvia. Aggiungere/rimuovere reti
  note non tocca il blocco `ap`.
- **Log**: tag `[wifi]` nel journal, senza password (i comandi sono
  redatti).
- **Comandi di diagnostica**:

  ```bash
  ./scripts/wifi-connect.sh --dry-run                  # stato + decisione
  ./scripts/wifi-connect.sh --dry-run --simulate no-link
  ./scripts/wifi-connect.sh --dry-run --simulate known
  ./scripts/wifi-connect.sh --test                     # test delle decisioni
  python3 test/wifi_manager_test.py
  journalctl -u namzero-wifi -f
  nmcli -t -f DEVICE,STATE,CONNECTION device status
  curl -s http://127.0.0.1:8080/api/wifi/status
  ```

  `--dry-run` legge lo stato con `nmcli` ma non esegue mai comandi che
  modificano NetworkManager. `--simulate no-link` e `--simulate known`
  ignorano lo stato corrente per verificare le due decisioni (AP o STA) in
  sicurezza.

### Test manuale dell'hotspot (rischioso)

Attivare l'AP butta giù l'SSH se passa su `wlan0`. **Prima** di avviarlo,
programmare un revert automatico staccato; sostituire `<rete-abituale>` con il
nome della connessione NM della rete abituale (si vede con
`nmcli -t -f NAME,TYPE connection show`):

```bash
# sul Pi, PRIMA di toccare l'AP (il revert gira da root, come il servizio)
sudo sh -c '(sleep 120; nmcli connection down namzero-lite-ap; \
  nmcli connection up "<rete-abituale>"; logger -t wifi "revert AP -> STA")' \
  >/tmp/wifi-revert.log 2>&1 &

# poi, con sudo (il servizio è root)
sudo systemctl restart namzero-wifi

# dal telefono: collegarsi a SSID "namzero-lite" e aprire http://10.42.0.1:8080
# dopo ~120 s, quando il revert è scattato:
journalctl -u namzero-wifi -n 100 --no-pager
nmcli -t -f DEVICE,STATE,CONNECTION device status
```

Se non si riesce a verificare in sicurezza, **non attivare l'AP**: `--dry-run`,
`--simulate` e `--test` coprono le decisioni. Il test reale serve solo a
validare hotspot, DHCP e raggiungibilità della web dal telefono.

## Caricamento

Cambio preset, cambio modello/IR, spostamento del mod e **Applica** nella
sezione Interfaccia audio ricostruiscono il motore (re-exec, ~0,5-2 s): la
pagina mostra un **rotellone** a tutto schermo e lo toglie solo quando lo stato
riporta il nuovo slot **e** il nuovo path preset (o, per i cambi file/posizione,
al primo stato dopo il riavvio). Timeout di sicurezza 6 s (8 s per l'audio).

I file statici (`index.html`, `ui.js`) sono riletti da disco a ogni richiesta,
quindi una modifica alla UI si vede ricaricando la pagina. `GET /api/presets`
invece è codice Python: dopo un aggiornamento bisogna riavviare `namzero-web`.
Senza sudo si può verificare su un'istanza manuale:

```bash
NAMZERO_WEB_PORT=8090 python3 web/server.py &
curl -s http://127.0.0.1:8090/api/presets
```

Con sudo: `sudo systemctl restart namzero-web`.

### Come raggiungere la web dall'AP

- `http://namzero-lite:8080` — funziona se `install.sh` ha creato il drop-in
  `/etc/NetworkManager/dnsmasq-shared.d/namzero-lite.conf` (`address=/namzero-lite/10.42.0.1`):
  i client dell'AP usano il DNS dell'AP e risolvono il nome;
- `http://namzero-lite.local:8080` — mDNS (iPhone/macOS; Android dipende);
- `http://10.42.0.1:8080` — IP dell'AP, sempre valido.

### Misurare le performance durante il test AP

`scripts/measure_ap.py` campiona %CPU del motore, load, temperatura, stato
WiFi (STA/AP, SSID, client AP) e legge xrun/max blocco dal log del motore.
Nessun sudo, nessuna modifica alla rete.

Prima di uscire (l'AP partirà da solo fuori casa):

```bash
cd ~/namzero-lite
nohup python3 scripts/measure_ap.py --seconds 1800 >/tmp/ap-bench.txt 2>&1 &
```

Al rientro: `cat /tmp/ap-bench.txt` (riepilogo: CPU media/max, xrun nel
periodo, max blocco, modi WiFi visti, verdetto). Opzioni: `--log /tmp/engine.log`
se il motore gira a mano, `--interval`, `--out`.

Se il Pi viene spento/riacceso fuori casa, avvia la misura con un oneshot:

```ini
# /etc/systemd/system/namzero-apbench.service
[Unit]
Description=AP bench
After=network.target namzero-lite.service
[Service]
Type=oneshot
ExecStart=/usr/bin/python3 /home/pi/namzero-lite/scripts/measure_ap.py --seconds 1800 --out /home/pi/ap-bench.txt
[Install]
WantedBy=multi-user.target
```

`sudo systemctl enable --now namzero-apbench` (poi `disable` quando non serve).

## API

| Metodo | Percorso | Note |
|---|---|---|
| GET | `/api/state` | snapshot dello stato (fallback del polling) |
| GET | `/api/events` | SSE: `data:` con lo snapshot a ogni cambiamento, heartbeat 15 s |
| GET | `/api/presets` | elenco preset: `[{"slot":0,"name":"vox_clean"}, ...]` da `config/presets.json` |
| GET | `/api/audio` | config audio + ingressi/uscite + stato del motore (`open`, `fallback`, errore) |
| GET | `/api/audio/devices` | device da `aplay -l` con card/device/nome/id e nomi `hw`/`plughw` |
| POST | `/api/audio` | valida e salva il blocco `audio`, poi reload del motore (200/400) |
| POST | `/api/cmd` | comando JSON al motore (`param`, `set`, `slot`, `boost`, `eq`, `tuner`, `looper`) |
| POST | `/api/save` | salva il preset |
| GET | `/api/files?kind=models|irs` | elenco file |
| POST | `/api/files/delete` | `{"kind":"models|irs","name":"…","force":bool}`; 409 + `used_by` se il file è citato da un preset e manca `force` |
| GET | `/api/nam` | `{"full": bool}` — opzione globale Run A2 Full |
| POST | `/api/nam` | `{"full": bool}`: salva e ricarica il motore |
| GET | `/api/wifi` | reti conosciute + blocco `ap` |
| POST | `/api/wifi` | salva reti e/o blocco `ap` (password AP 8-63 se abilitato) |
| GET | `/api/wifi/status` | `{"mode":"sta|ap|none","ssid":"…","ip":"…","ap_ssid":"…"}` da `nmcli` |
| POST | `/api/upload?kind=models|irs` | corpo = file, header `X-Filename` |

Il socket di controllo è `/tmp/namzero-lite-ctl.sock` (righe JSON).

## Socket di controllo (multi-client)

Il motore ascolta su `/tmp/namzero-lite-ctl.sock` (righe JSON). La web UI apre
una connessione per richiesta: manda il comando, poi `{"cmd":"state"}`, legge
l'ultima riga disponibile e chiude. L'unica eccezione è SSE: `/api/events` tiene
una connessione aperta finché il client resta collegato.

- Il motore accetta **tutte** le connessioni pendenti a ogni poll (backlog 64,
  fino a 128 client simultanei), legge da ognuno senza bloccarsi e tiene un
  buffer separato per client: un client lento non ferma gli altri.
- Lo stato e' in **broadcast**: la risposta a `state` e ogni snapshot periodico
  (circa 50 ms, solo quando lo stato cambia) vanno a tutti i client; chi si
  collega riceve subito uno snapshot, senza aspettare il poll successivo.
- I client che **non mandano comandi da piu' di 10 s** vengono chiusi dal
  motore, cosi' una connessione appesa non occupa un descrittore (vale anche se
  stanno leggendo i broadcast). Viene chiuso anche chi non smaltisce l'uscita
  (buffer oltre 1 MiB).
- Al cambio preset il motore fa re-exec: la socket viene chiusa e riaperta in
  ~0,3-0,5 s. Il client deve riconnettersi: la web UI (EventSource) lo fa da
  sola, il bridge SSE riconnette la socket ctl senza chiudere lo stream.

## Cambio preset e systemd

Il re-exec usa `execv`, quindi **il PID non cambia**: systemd (`Type=simple`,
`Restart=on-failure`) non vede un riavvio e non incrementa `NRestarts`. Se il
motore esce davvero per un errore (device audio perso **durante** il
funzionamento, `execv` fallito) esce con codice 1, cosi' `Restart=on-failure` lo
rilancia; un'uscita richiesta con `q`/Ctrl-C resta codice 0 e il servizio si
ferma. All'avvio, se **nessun** device audio si apre, non esce: resta in
modalita' offline (vedi sopra) per non entrare in crash loop.

Un'uscita 0 (`q`/Ctrl-C, SIGTERM gestito) non fa scattare `Restart=on-failure`;
un errore (codice 1) o un crash con segnale non gestito si'.

Senza sudo `deploy.sh` non puo' fermare il servizio con `systemctl`: usa
`pkill` (SIGTERM, gestito: uscita pulita). Se systemd rilancia il motore (per
esempio se il segnale arriva durante l'avvio), il processo resta col binario
vecchio: il deploy lo rileva e lo segnala. In quel caso serve
`sudo systemctl restart namzero-lite`.
