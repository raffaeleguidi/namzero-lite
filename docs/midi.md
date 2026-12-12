# Controllo MIDI

Documento d'implementazione: come il motore legge i segnali dell'XTONE, dove sta la
configurazione e perché il comportamento è lo stesso su tutti i preset.

## 1. File di configurazione: `config/midi.json`

Tutta la mappa MIDI vive qui, **non nei preset**. Prima stava nel blocco `"midi"` di
`vox_wah.json`, e questo faceva sì che cambiando preset cambiasse anche l'auto-engage
del wah. Ora un preset non può più influenzare il MIDI: se ne contiene ancora un blocco
`"midi"` viene caricato lo stesso, ma il blocco è **ignorato con un avviso**.

```json
{
  "enabled": true,
  "device": "hw:XTONE",
  "switches": "any",
  "expression": { "ccs": [7, 4, 1], "min_raw": 0, "max_raw": 127, "invert": false },
  "wah_autoengage": { "threshold": 0.10, "release_threshold": 0.05,
                      "engage_ms": 100, "release_ms": 500, "invert": true },
  "cc": { "gate": -1, "comp": -1, "filter": -1, "drive": 20, "mod": 10,
          "amp": 23, "ir": -1, "delay": 11, "reverb": -1 }
}
```

| Campo | Significato |
|-------|-------------|
| `enabled` | `false` equivale a `--no-midi` |
| `device` | nome del rawmidi; **per nome** (`hw:XTONE`) perché l'indice di scheda cambia al boot |
| `switches` | `any` (switch a stato, un messaggio per pressione) o `edge` (momentanei, 127 premuto / 0 rilasciato) |
| `expression.ccs` | **uno o più** CC (1–4) del pedale di espressione; il primo è quello principale |
| `expression.cc` | forma singola, ancora accettata: equivale a `"ccs": [<cc>]` |
| `expression.min_raw` / `max_raw` | estremi grezzi del pedale, per normalizzare 0–1 |
| `expression.invert` | rovescia la corsa del pedale (e quindi del filtro) |
| `wah_autoengage.*` | soglie e tempi del gate, vedi §4 |
| `cc` | un CC per azione; `-1` disattiva quel binding |

**Percorso**: `config/midi.json`, oppure `midi.json` accanto all'eseguibile, oppure
quello passato con `--midi-config <file>`. Se il file non esiste si usano i default
compilati (solo `mod` 10, `drive` 20, `delay` 11 — il comportamento storico).

**Precedenza**: default compilati → `midi.json` → flag da riga di comando
(`--midi-device`, `--no-midi`, `--expr-invert`, `--wah-invert`).

**Validazione**: il file viene rifiutato, con messaggio, se un CC è fuori da 0–127, se
due azioni usano lo stesso CC o se un CC coincide con quello dell'espressione. Anche
gli ingressi CC della G-Board (`gboard.mod_cc`/`drive_cc`/`boost_cc`) non possono
coincidere con un CC già usato (espressione, azioni, select, boost, looper,
navigazione 22/24/25): una pressione farebbe partire due azioni. Per autorizzare un
conflitto voluto si mette `gboard.allow_cc_conflicts: true`. Per la G-Board,
`gboard.preset_pc` e `gboard.pc_effects` devono essere booleani: un valore del tipo
sbagliato fa fallire il caricamento. Se sono entrambi `true` il file è accettato, ma
il motore avvisa all'avvio e i PC 0-7 hanno la priorità preset (vedi sotto). Un file
sbagliato deve fermare l'avvio: un binding muto è più difficile da diagnosticare di
un errore esplicito.

## 2. Azioni e CC

Gli slot della catena, nell'ordine in cui vengono comandati:

| Azione | CC nel file di esempio | Note |
|--------|------------------------|------|
| `gate` | -1 (nessuno) | il CC 25 è usato dalla navigazione (primo slot) |
| `comp` | -1 (nessuno) | il CC 22 è usato dalla navigazione (slot precedente) |
| `filter` | -1 (nessuno) | wah: on/off da tasto se assegnato; senza CC lo comanda il solo auto-engage |
| `drive` | 20 | banco A (fs2) |
| `mod` | 10 | banco A (fs1): on/off del mod |
| `amp` | 23 | non mappato dall'XTONE, libero |
| `ir` | 30 | banco C |
| `delay` | 11 | banco A (fs3) |
| `reverb` | -1 (nessuno) | il CC 24 è usato dalla navigazione (slot successivo) |
| espressione | 7 | pedale, banco A |
| `mod_select` | 32/33/34/35 | **seleziona** tremolo/univibe/flanger/phaser (un tasto per effetto); il chorus non ha un CC di default, si assegna qui; non e' un CC di slot |
| `drive_select` | 36/37/38 | **seleziona** fuzz/klon/tubescreamer (radio button) |
| `delay_select` | 45/46/47 | **seleziona** stereo/ping-pong/ping-pong stereo (radio button) |
| `boost` | 44 | **aumenta** il volume di `db` dB a fine catena (default +6); ripremendo torna al livello originale |

Il **FILTER** (wah) si mappa come gli altri slot: la sua riga accende e spegne
il wah da un CC o da un PC (`triggers.filter`). Nel file di esempio è `-1`,
cioè senza comando: i CC liberi dell'XTONE sono già presi dalla navigazione e
dal looper, e con il solo pedale l'auto-engage lo comanda da sé. Si assegna
dalla tabella in Impostazioni → MIDI, anche con **Learn**: premi Learn, premi
il tasto (o muovi il pedale), e la pagina compila tipo, numero e canale. Mentre muovi il
pedale di espressione l'auto-engage riprende il comando: la successiva
transizione del gate scrive lo stato che vede il pedale (vedi §4). Non compare
in `mod_select`, e il tipo `wah` nel mod non esiste più: un preset che lo
contiene viene letto come tremolo spento.

I gruppi dell'XTONE cambiano **solo i numeri di CC**: A = 10/20/11, B = 22/24/25,
C = 30/43/42. Con questa mappa i tre banchi coprono tutti gli slot tranne `amp`, che
non è assegnato dall'XTONE (il CC 23 è libero per un controller esterno).


### Comandare un'azione con un Program Change: `triggers`

Il campo `cc` mappa un'azione su un Control Change. Non basta quando la
pedaliera manda **Program Change** invece di CC: la G-Board, per esempio, in
Program mode manda `PC 11` sul canale 9 e non un CC. Il blocco `triggers`
permette di legare un'azione a un CC **o** a un PC, specificando il canale:

```json
"triggers": {
  "delay": {"kind": "pc", "num": 11, "channel": 9},
  "gate":  {"kind": "cc", "num": 20, "channel": 1}
}
```

- chiavi ammesse: le azioni-slot (`gate`, `comp`, `filter`, `drive`, `mod`,
  `amp`, `ir`, `delay`, `reverb`) e le selezioni di tipo (`mod.tremolo`, `mod.univibe`,
  `mod.flanger`, `mod.phaser`, `mod.chorus`, `drive.fuzz`, `drive.klon`,
  `drive.tubescreamer`, `delay.stereo`, `delay.ping_pong`,
  `delay.ping_pong_stereo`) più `boost`. Una azione-slot accende o spegne lo
  slot; una selezione sceglie *quale* variante usare (e ripremere lo stesso
  tasto la spegne);
- `kind`: `"cc"` oppure `"pc"`;
- `num`: 0..127 (il numero del CC o del Program Change);
- `channel`: 1..16 (canale MIDI, quello che nei byte è `0xB0|ch-1` / `0xC0|ch-1`).

`triggers` è **retrocompatibile**: se il blocco manca, valgono le regole di
`cc` come prima. Se un'azione compare in `triggers`, quella regola prevale
sulla sua voce in `cc`.

Due righe che prendono lo **stesso messaggio** (stesso `kind`, `num` e
`channel`) sono un errore: con una sola pressione partirebbero due azioni e il
motore ne eseguirebbe una sola, la prima in ordine di tabella (il flanger prima
del phaser), lasciando l'altra muta. Il file viene rifiutato al caricamento e il
salvataggio dalla UI lo blocca dicendo quali due righe si contendono il
messaggio. Lo stesso numero su **canali diversi** resta lecito: sono due comandi
distinti.

Per **togliere** una mappatura c'è la ✕ a fine riga in Impostazioni → MIDI:
svuota numero e LED, e al salvataggio la riga sparisce da `triggers` (la UI
manda `null`, che toglie la chiave invece di lasciarla com'era). Svuotare solo
il numero a mano e premere Salva ha lo stesso effetto.

Perché il canale è esplicito: due pedaliere diverse possono mandare lo stesso
numero su canali diversi, e senza il canale una pressione sul canale sbagliato
farebbe scattare l'azione. Con `kind: "cc"` il canale viene rispettato anche
per i Control Change.

### La G-Board non si configura

Con `triggers` la pedaliera non ha più bisogno di una sezione sua, perché tutto
quello che serviva era già implicito nella mappatura:

- **i LED** li accende **solo una riga mappata con una nota**: la nota del
  trigger se c'è (`"mod.phaser": {"led": 2}`), altrimenti nessun LED. Un
  effetto che non hai mappato non prende in prestito il LED di un altro: con 8
  LED e più di 8 funzioni, "il primo libero" vuol dire accenderne uno sbagliato
  (il flanger non mappato accendeva la nota 2 del phaser). Se lo vuoi in
  pedaliera, mappalo con la sua nota:
  `"triggers": {"delay": {"kind": "pc", "num": 3, "channel": 9, "led": 3}}`.
  Le note 0..7 corrispondono ai tasti (pulsante 1 = nota 0). Per scoprire quale
  nota corrisponde a quale tasto: `./scripts/led-sweep`.
  **Eccezione**: un file che per un gruppo di tasti (mod, drive, boost) non ha
  *nessun* trigger usa ancora `gboard.mod_led` / `drive_led` / `boost_led`; è
  il comportamento dei file scritti prima di `triggers`. Appena una riga del
  gruppo viene mappata, il gruppo passa al modo esplicito. La pagina mostra la
  nota implicita nel campo **Note send** delle righe già mappate, così salvando
  da un file vecchio non si perdono i LED.
- **lo stato dei LED** è quello dello slot, letto dallo stato del motore e non
  dalla strada che l'ha cambiato: MIDI, UI e caricamento preset passano tutti
  da `apply_leds()`, quindi accendere il delay dall'interfaccia accende anche il
  suo LED. (Prima non era così: solo `mod` e `drive` aggiornavano i LED dal
  percorso della UI.)
- **il device** si cerca da solo (`G_Boar`, `gboard`, `iCON`, `V106`): il nome
  resta scrivibile in `midi.json`, ma non è un dato da compilare.
- **i Program Change che non corrispondono a un trigger** cambiano preset, col
  numero come indice dello slot: è l'assunzione del Program mode della
  pedaliera, quindi non c'è un flag da attivare.

**Come si compila senza indovinare**: Impostazioni → MIDI → il pulsante
**Learn** accanto a ogni azione. Si preme Learn, si preme il tasto fisico, e la
pagina scrive tipo, numero e canale dell'evento ricevuto (`PC 11 · ch 9`).
Funziona sia con i CC sia con i PC perché il motore registra l'ultimo evento
**prima** di qualsiasi filtro. La colonna **Note send** scrive la nota del LED:
per le azioni senza tasto dedicato è l'unico modo di accenderne uno, per mod e
drive sostituisce la nota fissa di `gboard.mod_led/drive_led` (lasciandola vuota
resta quella).

### Il percorso PC "storico" della G-Board (`gboard.pc_effects`)

Se `midi.json` ha `gboard.pc_effects: true`, i PC 0-3 sul canale
`gboard.pc_effects_channel` (default 9) scelgono **sempre** tremolo, univibe,
flanger e phaser, e i PC 4-6 i drive: è la mappa cablata nata prima di
`triggers`, e non passa dalla tabella. Una riga di `triggers` con lo **stesso PC
e canale** ha la precedenza; su un **altro canale** no, e il messaggio arriva
alla tabella storica. Per questo un PC assegnato al phaser sul canale 1
continuava ad accendere il flanger: la pedaliera manda sul canale 9. Quando
`pc_effects` è acceso la pagina lo scrive sopra la tabella (`Program Change
cablati…`); per usare un PC con un'altra azione, mappala su quel canale (o
impara il tasto con Learn) e togli la riga che lo ruba con ✕.

### XTONE: i tre gruppi (A verde, B blu, C rosso)

L'XTONE cambia i CC che manda a seconda del gruppo selezionato:

| | A (verde) | B (blu) | C (rosso) |
|---|---|---|---|
| FS A | CC 10 | CC 22 | CC 30 |
| FS B | CC 20 | CC 24 | CC 43 |
| FS C | CC 11 | CC 25 | CC 42 |
| EXP | CC 7 | CC 4 | CC 1 |

Con la mappa attuale di `config/midi.json`:

| Gruppo | FS A | FS B | FS C | EXP |
|---|---|---|---|---|
| A (verde) | mod | drive | delay | espressione (CC 7) |
| B (blu) | slot precedente (22) | slot successivo (24) | primo slot (25) | espressione (CC 4) |
| C (rosso) | ir | libero (43) | libero (42) | espressione (CC 1) |

Il **gruppo blu** e' usato per la navigazione dei preset: **CC 22 = slot
precedente, CC 24 = slot successivo, CC 25 = primo slot**. Per questo gate, comp
e reverb non hanno piu' un CC (erano 25/22/24): restano comandabili da tastiera
(`g`, `c`, `r`) e si possono rimappare, per esempio sui CC liberi 43/42 del
gruppo rosso.

Due conseguenze:

- l'**espressione** funziona in tutti e tre i gruppi: il pedale manda CC 7 in A,
  CC 4 in B, CC 1 in C, e `expression.ccs` li ascolta tutti e tre
  (`[7, 4, 1]`). Una riga sola, non un CC per gruppo: il motore non distingue
  da dove viene la posizione, quindi cambiare gruppo non richiede altro;
- i gruppi B e C hanno CC liberi (43, 42) e CC gia' usati: sono i candidati per
  la navigazione dei preset, se non si vuole usare il Program Change della
  G-Board.

I tre gruppi sono la base su cui decidere la mappa: A per gli stomp, B/C per la
navigazione. La G-Board segue la stessa idea: **PC 0-7 = effetti sul canale 9**,
**PC 0-7 = preset sul canale 1** (futuro), **CC 50-57 = effetti** come alternativa.

### G-Board: PC 0-7 = effetti (canale 9), CC 50-57 = effetti

La G-Board ha una mappa separata, sempre in `config/midi.json`, e due modi:

- **Program mode** (Program Change): i PC **0-7** comandano gli effetti, sul
  canale `gboard.pc_effects_channel` (default **9**): PC 0-3 = mod, 4-6 = drive,
  7 = boost (`gboard.pc_effects: true`). Il canale **1** (`pc_preset_channel`)
  resta libero per i cambi preset (`preset_pc`, oggi spento): i due usi
  convivono perche' i canali sono separati. I PC sono **one-shot**.
- **Control/CC mode** (Control Change): i CC **50-57** comandano gli effetti,
  con la mappa qui sotto. In CC mode il firmware non espone i LED.

| Tasto | CC (effetti) | Azione | LED |
|---|---|---|---|
| 1 | 54 | mod tremolo | 0 |
| 2 | 55 | mod univibe | 1 |
| 3 | 56 | mod flanger | 2 |
| 4 | 57 | mod phaser | 3 |
| 5 | 50 | drive fuzz | 4 |
| 6 | 51 | drive klon | 5 |
| 7 | 52 | drive tubescreamer | 6 |
| 8 | 53 | boost on/off | 7 |

- I CC usano lo stesso comportamento dei radio button: lo stesso tasto spegne,
  un tasto diverso cambia tipo e accende.
- Per i CC conta solo il **fronte di salita 127**, con debounce 150 ms; il
  rilascio 0 non produce alcuna azione. La G-Board usa sempre questa regola,
  indipendentemente da `switches` (che descrive gli switch a stato dell'XTONE).
- I **LED** sono note **0-based** (nota N = LED del pulsante fisico N+1) e
  indipendenti dai numeri in ingresso: `gboard.mod_led`/`drive_led`/`boost_led`
  (default 0-3 / 4-6 / 7) sono le note Note On mandate al pedale. Al cambio
  preset lampeggia la nota dello slot. Cambiare un CC o un PC non cambia il LED.
- I vecchi **PC-effetto** (`gboard.mod_pc`/`drive_pc`/`boost_pc`) sono
  **deprecati** e spenti di default (`gboard.pc_effects: false`). Con
  `pc_effects: true` e `preset_pc: false` tornano a funzionare one-shot, senza
  cambiare preset. Se sono `true` entrambi, i PC 0-7 hanno la **priorità
  preset**: le azioni effetti legacy restano solo per PC diversi da 0-7 e il
  motore stampa un avviso all'avvio. Con entrambi `false` i PC sono ignorati.
- Dettagli e riconfigurazione del pedale: [g-board.md](g-board.md).

### Radio button: `mod_select`, `drive_select`, `delay_select`

Le tre mappe funzionano tutte allo stesso modo:

- slot **spento** + tasto → si accende con quella scelta;
- slot **acceso con un'altra scelta** + tasto → passa a quella (mutuamente esclusivi);
- slot **acceso proprio con quella scelta** + tasto → si spegne.

In pratica sono gruppi di radio button con la possibilità di tornare a "nessuno".
Ogni selezione **carica il set di parametri di quel tipo** (quello salvato nel
preset, o i default del tipo se non c'è): il tasto produce subito un suono
sensato e non si porta dietro i valori della variante precedente.

## 3. Dai byte rawmidi allo slot

```
rawmidi (hw:XTONE)
   └── MidiInput::poll()          non bloccante, running status
        └── MidiEvent             status + due dati, per tutti i "channel voice"
             └── tabella cc→azione (128 voci, costruita all'avvio)
                  └── SwitchDebounce        fronte/tempo, 150 ms
                       └── chain.set_enabled(slot, …)   atomico, crossfade 5 ms
```

- Gli ingressi sono **due**: il rawmidi dell'XTONE e la socket del bridge BLE
  (`midi.ble.socket`, vedi [ble.md](ble.md)). Il parser e' lo stesso, quindi il
  comportamento non cambia da dove arriva il messaggio.
- Il parser accetta anche **note, program change e pitch bend**: servono alla
  G-Board (Program Change) e ai controller che non mandano solo CC; i messaggi
  non mappati vengono ignorati.
- Il clock realtime (≥ `0xF8`) e i messaggi di sistema vengono ignorati; il running
  status è supportato.
- Il thread MIDI fa `poll` ogni 2 ms e non alloca nel ciclo.
- La tabella `cc → azione` è un array di 128 interi costruito una volta: il thread non
  fa catene di confronti. Le collisioni sono già state rifiutate dal loader.
- I CC della G-Board (50-57) sono riconosciuti **prima** della tabella e hanno un
  loro `SwitchDebounce` sempre in modo `edge`: fronte 127 = pressione, rilascio 0
  ignorato. I Program Change passano dallo stesso codice ma restano one-shot
  (nessun debounce): con `preset_pc` i PC 0-7 cambiano preset, con
  `pc_effects` eseguono le vecchie azioni effetto. La config viva ha entrambi
  a `false`, quindi i PC sono ignorati.
- I toggle scrivono lo stato dell'app e `chain.set_enabled`; il thread audio legge solo
  atomici. Tastiera e MIDI condividono un mutex perché scrivono lo stesso stato.

## 4. Auto-engage del FILTER (wah)

Il wah non è più un tipo di mod: vive nel blocco **FILTER**, una seconda istanza
di `ModSlot` (tipo `wah`) sempre presente in catena **prima del drive**. Non ha
un pulsante nella UI e il flag `on` dei preset viene ignorato (`save_preset` lo
riscrive sempre spento). Si accende dal pedale, oppure da un tasto MIDI se alla
riga `filter` è assegnato un CC/PC.

Macchina a stati in `src/control/wah_autoengage.h`, isolata per poterla testare
senza audio:

- si accende se l'**attivazione** resta sopra `threshold` (10%) per `engage_ms` (100 ms);
- si spegne se resta sotto `release_threshold` (5%) per `release_ms` (500 ms);
- due soglie = isteresi di posizione, due tempi = accendere subito e spegnere senza
  tagliare una nota che sfuma.

**Polarità** (`wah_autoengage.invert`): di norma attivazione = posizione (tacco 0 →
punta 1) e il wah si accende verso la punta. Con `invert` l'attivazione è `1 − posizione`:
la punta diventa la zona spenta e il wah si accende appena la si lascia. È diverso da
`expression.invert`, che rovescia la mappa del pedale (e quindi la corsa del filtro).

**Proprietà del FILTER**:

1. All'avvio è sempre spento, con o senza MIDI. In esecuzione lo comandano due
   strade: l'auto-engage dell'espressione e, se mappata, l'azione `filter`.
2. Il pedale (CC 7/4/1) aggiorna `filter.position` e, tramite l'auto-engage,
   accende/spegne solo lo slot filter con `chain.set_enabled(i_filter, ...)`.
   L'ultimo evento vince: un tasto premuto mentre il pedale è fermo resta
   efficace finché il gate non cambia stato.
3. Il mod è un altro slot: l'auto-engage non salva e non ripristina il suo stato
   (tipo e on/off restano quelli scelti dall'utente). Il vecchio `ModArbiter` è
   stato rimosso.
4. Finché il pedale non manda la **prima posizione** il gate resta spento: all'avvio non
   si sa dove sta il pedale.

## 5. Log

Il motore non stampa piu' i singoli messaggi MIDI: restano solo warning/errori
reali e una riga per azione eseguita (toggle di uno slot, auto-engage, cambio
preset), visibile con `journalctl -u namzero-lite`. Per misurare un controller
sconosciuto si legge lo stato dalla web UI (`/api/state` e il blocco `gboard`)
oppure si usa un monitor ALSA esterno al motore.

## 6. Switch: `any` contro `edge`

Due famiglie di controller, comportamento opposto:

| Modo | Messaggi per pressione | Regola |
|------|------------------------|--------|
| `any` (default) | uno, con valore che alterna 127/0 | ogni messaggio è una pressione, **anche con valore 0** |
| `edge` | due: 127 premuto, 0 rilasciato | conta solo il fronte di salita |

Sbagliare modo: con `edge` su switch a stato si ignora metà delle pressioni (i valori 0);
con `any` su switch momentanei il rilascio conta come seconda pressione e il blocco si
accende e rispegne subito. Il debounce è 150 ms in entrambi i casi; in `edge`, se il
controller non manda mai il rilascio, due pressioni si distinguono dopo 600 ms.

La G-Board fa eccezione: i suoi CC 50-57 usano **sempre** un debounce dedicato in
modo `edge`, perché i suoi pulsanti mandano 127/0. `switches` vale solo per l'XTONE.

## 7. Test

Senza ALSA, quindi eseguibili anche fuori dal Pi:

| Test | Copre |
|------|-------|
| `switch_debounce_test` | modi `any`/`edge`, rimbalzi, pressione tenuta a lungo, soli-127 |
| `wah_autoengage_test` | soglie, isteresi, tempi, polarità invertita del gate |
| `filter_test` | blocco FILTER come seconda istanza wah, posizione indipendente, tabella dei 4 tipi di mod |
| `midi_config_test` | default, file completo, `-1`, doppioni, conflitto con l'espressione, `filter` da CC/PC, `wah` rifiutato in `mod_select`, JSON rotto, CC/LED G-Board e collisioni, default/parse/validazione di `preset_pc`/`pc_effects`, routing dei PC (preset, legacy, ignorati) |
| `gboard_cc_runtime.py` (sul Pi, non ctest) | inietta CC 50-57 sulla socket BLE: mod/drive/boost, LED con le note 0-7 (0-based), debounce, rilascio ignorato; i PC-effetto legacy solo se `pc_effects=true` e `preset_pc=false` |
| `gboard_pc_runtime.py` (sul Pi, non ctest) | inietta PC sulla socket BLE: PC 0-7 -> slot 0-7 (stato, `.last_slot`, preset), PC ignorati con entrambi i flag off, priorita' preset/avviso con entrambi true, PC-effetto legacy con `pc_effects=true`, one-shot |
| `drive_klon_test` | modello Klon (non MIDI, ma sta nello stesso slot comandato dai CC) |

```bash
cmake --build build -j1 && cd build && ctest
```

## 8. Problemi tipici

| Sintomo | Causa probabile |
|---------|-----------------|
| I CC 50-57 della G-Board non fanno nulla | manca `gboard.mod_cc`/`drive_cc`/`boost_cc` in `midi.json`, il device non è `hw:V103`, o il pedale non è in Control/CC mode |
| I PC 0-7 della G-Board non fanno nulla | è voluto: `gboard.preset_pc` e `gboard.pc_effects` sono `false`, quindi i Program Change sono ignorati |
| Il rilascio del pedale fa un'altra azione | la G-Board deve mandare 127/0; con un controller a stato (un solo messaggio per pressione) servono i CC della mappa XTONE, non quelli G-Board |
| Il blocco si accende e si spegne subito | switch momentanei con `switches: any` → mettere `edge` |
| Metà delle pressioni ignorate | switch a stato con `switches: edge` → mettere `any` |
| Il wah non si spegne mai | manca `wah_autoengage.invert` per la convenzione "punta = spento" |
| Il filter non si accende | il gate aspetta la prima posizione del pedale, o il pedale è sulla punta con `invert`, o il CC assegnato a `filter` è coperto da un altro binding (il file viene rifiutato e si usa la mappa precedente) |
| Il filter resta spento e la UI dice off | non è un guasto: senza un CC assegnato alla riga `filter` si accende solo con l'espressione |
| `Operation not permitted` all'avvio | non è MIDI: mancano le capability realtime, vedi README |
