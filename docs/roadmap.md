# Roadmap

## In corso

Niente in questo momento: la voce che stava qui (accordatore) è chiusa, vedi
sotto.

## Fatto

- **Accordatore** (modale grande, SSE) + **pitch di riferimento** nelle
  Impostazioni: analisi del dry, nota/cent/frequenza a 10–20 Hz via
  `/api/events`, transpose/ref personalizzabili, mute. Costo misurato sul Pi
  ~1,0 ms per analisi.
- **MIDI learn + tabella in Impostazioni**: una riga per azione con canale, tipo
  (CC o PC), numero e nota del LED; **Learn** prende il prossimo evento dal
  motore e compila i tre campi. La mappa resta in `midi.json` e i preset non la
  toccano — `6746155`, `ed0d1ef`.
- **MIDI con canale esplicito** (`triggers`): stesso numero su canali diversi
  comanda azioni diverse; i PC della pedaliera entrano dallo stesso percorso —
  `ed0d1ef`.
- **filter (wah) mappabile**: la riga `filter` accende/spegne il wah da un CC o
  da un PC come gli altri slot; senza CC assegnato resta comandato dal solo
  auto-engage, quindi i `midi.json` esistenti non cambiano comportamento
  ([docs/midi.md](midi.md) §2). Non ancora committato.
- **Icona macOS in Dock e Cmd-Tab**: la `.icns` del bundle viene impostata
  esplicitamente come icona del processo, perché `Contents/MacOS/namzero-lite`
  fa `exec` del Python del venv e dopo l'`exec` macOS perdeva l'associazione
  col bundle ([docs/macos.md](macos.md)). Non ancora committato.
- **Interfaccia audio configurabile** (device/buffer/periodi/ingresso, offline,
  fallback, UI Impostazioni) — `219e891`.
- **Preset dai PC della G-Board**: Program mode = slot 0–7, Control/CC mode = effetti
  (CC 50–57), LED invariati, `preset_pc`/`pc_effects`, test 99+30 — `32504b5`.
- **AP di fallback WiFi**: il servizio `namzero-wifi` collega le reti note e,
  se nessuna è raggiungibile entro ~10 s, avvia un hotspot WPA2
  (`namzero-lite`, DHCP `shared` di NetworkManager). In AP riscansiona ogni
  ~50 s e torna in STA appena compare una rete nota; isteresi sulla perdita
  della STA, una sola radio (AP *o* STA), dry-run/test sicuri, stato e
  credenziali AP nelle Impostazioni.

## Da fare

### Refactoring: isolare un driver per la G-Board

Le specificità della pedaliera sono sparse nel motore e questo ha già prodotto
errori veri, non ipotetici. Ogni volta che si toccava qualcosa lì si rompeva
qualcosa d'altro, e il sintomo era sempre "non funziona" senza indizi.

**Cosa è specifico della G-Board, oggi sparso:**

- **i LED**: otto note 0–7, una per tasto, assegnate *per tipo attivo* (4 mod,
  3 drive, 1 boost) invece che per slot. È la regola che ho sbagliato tre volte
  di fila (`apply_leds` in `src/main.cpp`), e che convive con il vincolo di
  mandare solo ai cambi reali perché il firmware 1.06 va in tilt con le raffiche.
- **i Program Change 0–7 sul canale 9**, che in Program mode sono gli unici
  messaggi che manda (nessun CC: misurato), con 4 copie per pressione da
  filtrare con un debounce dedicato.
- **la mappatura per tasto** di mod/drive/boost, con note LED indipendenti dai
  CC/PC (`gboard.*` in `midi.json`).
- **il nome del device**, che cambia fra ALSA (`hw:V106`) e CoreMIDI
  (`iCON G_Boar V1.03`), oggi cercato per sottostringa con una lista di
  candidati.
- **lo stato dei LED** in `/api/state`, per la diagnostica.

**Perché farlo**: oggi queste regole stanno in tre punti (il parsing di
`midi_config.cpp`, il dispatch in `main.cpp`, la UI) e non c'è un posto dove
leggere "come funziona la pedaliera". Il costo si è già pagato: quattro giri
di correzioni sui LED, ciascuno con una regressione diversa.

**Forma proposta**: un `GboardDriver` con una superficie stretta -
`configure(midi_cfg)`, `on_event(event) -> bool` (consumato o no),
`sync_leds(state)`, `describe() -> json`. Il motore non deve sapere che i LED
sono note 0–7 né che i tasti sono per tipo: lo sa il driver. La mappatura resta
in `midi.json`, il driver la interpreta.

Da fare **insieme ai test**: il driver è testabile senza hardware (stato in,
byte MIDI out), che è l'unico modo di non tornare a indovinare. `scripts/led-sweep`
e la diagnostica `midi_diag` restano gli strumenti per il collaudo sul campo.

### Altre cose

Nessun'altra feature pianificata. Restano le **verifiche manuali** e i
**rimandati**.

## Verifiche manuali (hardware/rete)

- `sudo ./scripts/install.sh` → installa anche `namzero-wifi` e il drop-in DNS
  per `http://namzero-lite:8080`; cambia la password AP (default `namzero-lite`);
  test AP fuori casa con `scripts/measure_ap.py` (vedi docs/web.md).
- **G-Board** (editor iCON): Control/CC mode = CC 50–57 (mod/drive/boost); i
  PC 0–7 fanno gli effetti legacy con `pc_effects: true` (com'è il
  `config/midi.json` di esempio: `preset_pc: false`, `pc_effects: true`) e i
  preset con `preset_pc: true`; con entrambi `false` sono ignorati. Note On dei
  LED 0-based (note 0-7).
- **Filter da MIDI**: assegna un CC/PC libero alla riga `filter` in
  Impostazioni → MIDI (anche con Learn), premi il tasto: il wah deve accendersi
  e spegnersi, e l'auto-engage deve riprendere il comando muovendo il pedale.
- **Accordatore**: 415.3/0 oppure 440/−1; cantini B3/E4; ronzio; nota verde.
- **EQ/Volume +6 dB**: livelli (soft_clip); EQ off lascia comunque il volume.
- **Interfaccia audio**: `plughw:XTONE` + Applica; distacco/recupero XTONE; stato
  offline; sezione da telefono.
- **Looper**: REC/PLAY/DUB, stop/riprendi, clear, con il gruppo rosso.

## Rimandati / da valutare

- Ricerca **TONE3000** dentro la GUI (piano commerciale; oggi c'è il flusso Select).
- **Controlli analogici** (ESP32/ADC) per potenziometri fisici.
- Looper: undo dell'ultimo layer, export WAV su SD.
- Cambio preset in-process (oggi re-exec ~0,5 s).
- Audio: hotplug/riconnessione a caldo; ingressi >2 canali; kHz nativo (oggi 48k
  interno / `plughw:` per 44.1k).

## Fatto

- **EQ globale 5 bande** + **volume globale +6 dB**, **combo preset**, **UI
  progressiva iPhone** (hamburger, font 16, touch 44, safe-area) — `dbccb70`,
  `85ad06d`, `7f60ed5`.
- **Ctl multi-client** + SSE-ready broadcast, exit code corretti, fix build/deploy
  — `953d3e5`.
- **Filter/mod**: wah nel filter fisso prima del drive, mod spostabile pre/post
  IR — `f3d4068`, `d9351a2`.
- **Looper** (fine catena, quantizzato, gruppo rosso), **TONE3000** (Select +
  import), **WiFi reti note**, **defaults/undo/save**.
