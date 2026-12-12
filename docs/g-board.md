# iCON G-Board

Pedaliera USB MIDI con **8 pulsanti e 8 LED**, vista dal Pi come card
`hw:V103` (rawmidi `hw:2,0,0`). E' **opzionale**: se non e' collegata il motore
parte e suona lo stesso (con due avvisi) e i LED non danno errore.

La config viva usa la G-Board in **Program mode**: i pulsanti mandano Program
Change **0-7 sul canale 9** e comandano gli **effetti**
(`gboard.pc_effects: true`, `gboard.pc_effects_channel: 9`): PC 0-3 = mod
(tremolo/univibe/flanger/phaser), PC 4-6 = drive (fuzz/klon/tubescreamer),
PC 7 = boost. Il **canale 1** e' riservato ai futuri cambi preset
(`preset_pc`, oggi spento).

I **LED** sono Note On **0-based** sul canale 1: la nota N accende il LED del
pulsante fisico N+1 (pulsante 1 = nota 0, pulsante 8 = nota 7), quindi mod 0-3,
drive 4-6, boost 7. In **Control/CC mode** il firmware della G-Board non espone
il controllo LED: per i LED serve la Program mode.

## Program mode: PC 0-7 = effetti (canale 9)

| Pulsante | PC | Funzione | LED (nota) | Config in `midi.json` |
|---|---|---|---|---|
| 1 | 0 | tremolo | 0 | `gboard.mod_pc[0]` |
| 2 | 1 | univibe | 1 | `gboard.mod_pc[1]` |
| 3 | 2 | flanger | 2 | `gboard.mod_pc[2]` |
| 4 | 3 | phaser | 3 | `gboard.mod_pc[3]` |
| 5 | 4 | fuzz | 4 | `gboard.drive_pc[0]` |
| 6 | 5 | klon | 5 | `gboard.drive_pc[1]` |
| 7 | 6 | tubescreamer | 6 | `gboard.drive_pc[2]` |
| 8 | 7 | boost on/off | 7 | `gboard.boost_pc` |

## Cambio preset da PC (canale 1, futuro)

Con `gboard.preset_pc: true` i Program Change **0-7 sul canale**
`gboard.pc_preset_channel` (default 1) selezionano gli slot 0-7 con lo stesso
percorso della tastiera (`switch_slot` + `current_slot`, `.last_slot`, re-exec
~0,5 s). Gli effetti restano sul canale `pc_effects_channel` (default 9), quindi
i due usi convivono. I PC sono **one-shot**: nessun debounce.

### Cosa manda davvero, e il debounce

Misurato con un ascoltatore CoreMIDI indipendente sulla pedaliera collegata
(firmware 1.06): i tasti mandano **solo Program Change 0-7 sul canale 9**, e
**ogni pressione arriva 4 volte**, a pochi millisecondi di distanza. Non manda
nessun CC in Program mode.

Conseguenze pratiche:

- il numero di un tasto è **0-7**, non 50-57: mappare un tasto su un CC 50 o su
  un PC 11 significa non ricevere mai niente, e il sintomo è "il pedale non fa
  nulla";
- il debounce sui PC (150 ms) riduce le 4 copie a **una** commutazione:
  verificato mandando 4 copie a 60 ms, il motore commuta una volta sola. Senza,
  ogni pressione farebbe on+off e l'effetto sembrerebbe non rispondere;
- le copie sono contate in `midi_diag` e stampate come `midi: PC N chM`, quindi
  se un tasto non risponde si vede subito se il messaggio arriva.

**Se la pedaliera smette del tutto di rispondere** (nessun evento, learn muto):
con il firmware 1.06 è successo, ed è uno stato della pedaliera, non del
software. Si risolve staccando e riattaccando l'USB. Il motore manda i LED solo
ai cambi reali proprio per ridurre il rischio di mandarla in quello stato.

## Control/CC mode: CC 50-57 = effetti

| Pulsante | CC | Funzione | LED (nota) | Config in `midi.json` |
|---|---|---|---|---|
| 1 | 54 | tremolo | 0 | `gboard.mod_cc[0]` |
| 2 | 55 | univibe | 1 | `gboard.mod_cc[1]` |
| 3 | 56 | flanger | 2 | `gboard.mod_cc[2]` |
| 4 | 57 | phaser | 3 | `gboard.mod_cc[3]` |
| 5 | 50 | fuzz | 4 | `gboard.drive_cc[0]` |
| 6 | 51 | klon | 5 | `gboard.drive_cc[1]` |
| 7 | 52 | tubescreamer | 6 | `gboard.drive_cc[2]` |
| 8 | 53 | boost on/off | 7 | `gboard.boost_cc` |

Il **filter (wah)** non ha un tasto dedicato ne' un LED in questa mappa (i tasti
sono otto e gia' tutti assegnati): si accende con l'auto-engage dell'espressione,
o con un CC/PC se lo assegni alla riga `filter` (il LED, se serve, si scrive in
`triggers.filter.led`). I quattro tasti mod coprono
tremolo/univibe/flanger/phaser.

Il **chorus** non sta in queste tabelle da quattro: gli otto tasti sono gia'
tutti assegnati, e i quattro posti mod sono i tipi storici (l'indice e' anche
quello dei LED, quindi aggiungerne un quinto in mezzo sposterebbe i LED dei tipi
successivi). Per averlo in pedaliera si mappa la sua riga in Impostazioni → MIDI
(`mod.chorus`), scegliendo un CC/PC e una nota LED liberi: quelle righe non
hanno il limite dei quattro posti.

## PC-effetto legacy (deprecati)

I vecchi PC 0-7 usati come effetti (mod 4-7, drive 0-2, boost 3) restano nel
codice solo per compatibilita'. Sono **spenti di default**:

- `pc_effects: false` (default): i campi `mod_pc`/`drive_pc`/`boost_pc` sono
  ignorati;
- `pc_effects: true` e `preset_pc: false`: tornano a funzionare come prima,
  **one-shot** (nessun debounce), senza cambiare preset;
- `preset_pc: true` **e** `pc_effects: true`: i PC 0-7 hanno la **priorita'
  preset** e cambiano slot; le azioni effetti legacy restano possibili solo per
  PC **diversi da 0-7**. All'avvio il motore stampa un avviso a runtime.

In pratica: la config viva ha `preset_pc: false` e `pc_effects: false`, quindi
tutti i PC sono ignorati e la pedaliera lavora solo in Control/CC mode. Per
riattivare i preset dai PC servirebbe `preset_pc: true`; per i vecchi effetti
via PC `preset_pc: false` e `pc_effects: true`.

## Mappa MIDI

### Ingresso (G-Board -> motore)

- **Program Change** (Program mode): con `preset_pc: true` i PC 0-7
  selezionano gli slot 0-7. Nella config viva i PC sono **ignorati**. Restano
  **one-shot**: ogni PC e' una pressione, senza debounce. Il cambio preset fa
  re-exec e lampeggia il LED dello slot.
- **Control Change** (Control/CC mode): i CC della tabella. Un messaggio con
  valore **127** e' una pressione; il rilascio (**0**) non fa nulla. Il
  debounce e' di 150 ms e agisce sul fronte di salita, quindi tenere premuto o
  ricevere un rimbalzo non produce un secondo toggle.
- I CC dei mod e dei drive sono **radio button spegnibili**: premere un tasto
  diverso cambia effetto e lo accende; ripremere lo stesso lo spegne.
- Il tasto 8 (CC 53) e' un **interruttore** del boost di fine catena: acceso
  resta acceso, spento resta spento.
- I CC degli effetti e le note LED **non cambiano** con il nuovo uso dei PC.

### Uscita (motore -> LED)

- **Note On**, canale 1, con la nota della **riga mappata** (`led`) se c'e',
  altrimenti nessun LED, velocity **127 = acceso / 0 = spento**. Un tipo non
  mappato non prende in prestito il LED di un altro: se il flanger non ha una
  riga, accendere il flanger non accende niente. Fanno eccezione i file che per
  un gruppo (mod, drive, boost) non hanno *nessun* trigger: li' valgono
  `gboard.mod_led`, `gboard.drive_led`, `gboard.boost_led` (default 4-7 /
  0-2 / 3), come prima di `triggers`.
- Le note dei LED sono **indipendenti** dai CC/PC: si puo' cambiare il CC di un
  pulsante senza toccare il LED, e viceversa.
- Il motore tiene lo stato **per nota**: se due sorgenti puntano lo stesso LED,
  resta acceso finche' almeno una delle due lo vuole acceso, e si manda un
  messaggio solo quando lo stato cambia davvero.
- Il motore rimanda lo stato completo degli 8 LED:
  - all'avvio (tutte le note spente, poi lo stato del preset: cosi' non restano
    accesi LED di un processo precedente);
  - a ogni cambio di mod/drive/boost (CC o PC del G-Board, tastiera, UI).
- I tasti mod/drive/boost usano la nota della **loro riga** se c'e'
  (`"mod.phaser": {"led": 2}`), altrimenti non ne accendono nessuna. Il LED di
  un tipo di mod non e' l'indice del tipo: chi mappa il phaser sulla nota 2
  accende la 2, e la 3 resta libera per il delay. Per dare un LED a un'altra
  azione — il delay, per esempio — si scrive la nota nel suo trigger:
  `"delay": {"kind": "pc", "num": 3, "channel": 9, "led": 3}`.
- Le note fuori da 0..7 non vengono inviate: la pedaliera non ha quel LED e il
  messaggio non accende niente. Per scoprire quale nota corrisponde a quale
  tasto: `./scripts/led-sweep`.
- In `/api/state`, il blocco `gboard` riporta la mappa configurata, i flag
  `preset_pc`/`pc_effects` e l'ultimo stato mandato ai LED (`gboard.leds`:
  `[{note, on}, ...]`), utile per la diagnostica e per i test anche senza
  pedaliera collegata.

## Configurazione

```json
"gboard": {
  "device": "hw:V103",
  "mod_cc":    [54, 55, 56, 57],
  "drive_cc":  [50, 51, 52],
  "boost_cc":  53,
  "mod_led":   [4, 5, 6, 7],
  "drive_led": [0, 1, 2],
  "boost_led": 3,
  "preset_pc": false,
  "pc_effects": false,
  "flash_ms": 150
}
```

- `device`: porta rawmidi del G-Board (ingresso LED in uscita). Vuoto = niente LED.
- `mod_cc` / `drive_cc` / `boost_cc`: CC in ingresso, nell'ordine
  tremolo/univibe/flanger/phaser, fuzz/klon/tubescreamer e boost. `-1`
  disattiva una singola voce.
- `mod_led` / `drive_led` / `boost_led`: note MIDI dei LED, stesso ordine.
  `-1` lascia quel LED spento/non pilotato.
- `preset_pc`: default `false` nella config viva. Con `true` i PC 0-7
  selezionano gli slot 0-7 (Program mode = preset). Con `false` i PC non
  cambiano preset.
- `pc_effects`: default `false`. Con `true` i vecchi PC-effetto
  (`mod_pc`/`drive_pc`/`boost_pc`) tornano attivi. Se anche `preset_pc` e'
  `true`, i PC 0-7 fanno il preset (priorita' preset) e il motore avvisa
  all'avvio; gli effetti legacy restano solo per PC fuori 0-7.
- `preset_pc: false` + `pc_effects: false`: i PC sono **ignorati** (config viva).
- `mod_pc` / `drive_pc` / `boost_pc`: Program Change storici degli effetti,
  **deprecati** e non presenti nella config viva. Servono solo con
  `pc_effects: true`; `-1` li disattiva. Se un array `*_led` non c'e' nel file,
  per compatibilita' si usano i valori `*_pc` come note LED.
- `flash_ms`: durata del lampeggio del LED dello slot al cambio preset.
- `allow_cc_conflicts`: default `false`. Di norma un `*_cc` che coincide con
  un CC gia' usato (espressione, azioni, select, boost, looper, navigazione
  22/24/25) fa fallire il caricamento con un errore chiaro, perche' una
  pressione farebbe partire due azioni. Metterlo a `true` solo se il doppio
  effetto e' voluto.

I flag `preset_pc` e `pc_effects` devono essere booleani: un valore di tipo
sbagliato fa rifiutare `midi.json` all'avvio, invece di essere ignorato in
silenzio.

**Riconfigurare il pedale**: con il software iCON si sceglie il modo. In
**Program mode** ai pulsanti si assegnano i Program Change 0-7 (un pulsante per
slot); in **Control/CC mode** si assegnano i CC 50-57. Dopo la modifica
aggiorna `midi.json` con gli stessi numeri: la coppia pedaliera + file deve
restare allineata. I LED non richiedono di essere riprogrammati: il motore
manda sempre le note 4-7/0-2/3, salvo diversa scelta in `midi.json`.

## Verifica

Con il motore avviato, un cambio effetto da CC (o un cambio preset dalla UI)
lascia una riga in `journalctl -u namzero-lite`, per esempio:

```
  boost: on (CC53)
  mod: tremolo on (CC54)
  preset: slot 0
slot 0: config/presets/vox_clean.json
```

Il vecchio log per-messaggio MIDI e gli script di sniffing sono stati rimossi:
per la diagnostica si usa lo stato della web UI (`/api/state`, blocco `gboard`)
e i test runtime qui sotto. Se un tasto non produce nessuna riga, il CC non e'
quello del file o il device non e' la porta `hw:V103`.

Test automatici sul Pi (iniettano i byte sulla socket BLE e controllano
stato/LED/debounce):

```bash
# CC 50-57 (mod/drive/boost), LED e debounce
python3 test/gboard_cc_runtime.py

# PC: con la config viva (entrambi i flag false) verifica che siano ignorati;
# --all prova anche gli altri tre casi cambiando config con backup e riavvio
python3 test/gboard_pc_runtime.py --mode ignored --repo ~/namzero-lite
```
