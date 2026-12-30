# Preset

Un preset e' un file JSON in `config/presets/` che descrive lo stato degli slot
e il comportamento del motore. L'**interfaccia audio** non e' piu' una scelta del
singolo preset: vive nel blocco `audio` di `config/presets.json` (vedi sotto), e'
globale e si applica a tutti i preset. Un preset si carica con `-p`/`--preset`;
i flag da riga di comando e `-p` sono alternativi (mescolarli renderebbe ambiguo
chi vince, e i due percorsi divergerebbero in silenzio).

Il preset viene letto **una volta sola, all'avvio**: modificare il file con il
programma in esecuzione non cambia niente. Per sentire le modifiche va riavviato.

## Schema

Tutte le chiavi sono opzionali: quello che manca resta al default. Il file di
esempio piu' completo e' `config/presets/vox_delay.json`.

```json
{
  "version": 1,
  "name": "VOX AC30 + tremolo + delay",
  "slots": {
    "gate":   { "on": true,  "threshold_db": -55, "attack_ms": 2, "release_ms": 120 },
    "comp":   { "on": false, "threshold_db": -18, "ratio": 3,
                "attack_ms": 10, "release_ms": 150, "makeup_db": 3 },
    "drive":  { "on": false, "type": "fuzz",
                "params": {
                  "fuzz":         { "amount": 0.15, "tone": 0.50,
                                    "level_db": 0, "blend": 0.40,
                                    "mid_db": 4.0, "low_db": 5.0 },
                  "klon":         { "amount": 0.30, "tone": 0.55, ... },
                  "tubescreamer": { "amount": 0.30, "tone": 0.50, ... } } },
    "filter": { "on": false, "rate_hz": 1.0, "depth": 0.5, "q": 3.0,
                "mix": 1.0, "low_hz": 350, "high_hz": 2200,
                "position": 0.5 },
    "mod":    { "on": true,  "type": "tremolo", "position": "pre_amp",
                "params": {
                  "tremolo": { "rate_hz": 4.5, "depth": 0.6,
                               "fx_mix": 0.5, "feedback": 0.0,
                               "level_db": 0.0 },
                  "univibe": { ... }, "flanger": { ... }, "phaser": { ... },
                  "chorus":  { ... } } },
    "amp":    { "on": true,  "file": "models/vox_ac30_a2.nam",
                "slim": 0.49, "trim_db": -6, "input_db": 3.0 },
    "ir":     { "on": false, "file": "", "taps": 2048, "output_db": -2.0 },
    "delay":  { "on": true, "mode": "stereo",
                "params": {
                  "stereo":          { "time_ms": 350, "feedback": 0.35,
                                       "mix": 0.25, "tone": 0.50 },
                  "ping_pong":       { ... },
                  "ping_pong_stereo":{ ... } } },
    "reverb": { "on": true,  "mix": 0.2, "size": 0.5, "damp": 0.45 }
  },
  "stats": false
}
```

### Slot multi-effetto: un set di parametri per variante

`mod`, `drive` e `delay` hanno piu' varianti nello stesso slot (`mod.type` con
cinque tipi, `drive.type` con tre, `delay.mode` con tre). **Ogni variante ha il
proprio set di parametri e i propri default**: scegliendo un tipo il motore
carica quel set, e tornando indietro ritrova i valori lasciati. E' quello che
evita il salto di suono quando si passa, per esempio, dal tremolo al flanger:
senza set separati il flanger si portava dietro rate e feedback del tremolo.

Nel preset i set stanno in `params`, indicizzati per nome della variante;
`on`, `type` (o `mode` per il delay) e `position` restano al primo livello:

```json
"mod": {
  "on": true, "type": "flanger", "position": "post_ir",
  "params": {
    "tremolo": { "rate_hz": 6.0, "depth": 0.3, "fx_mix": 0.5,
                 "feedback": 0.0, "level_db": 0.0 },
    "univibe": { ... },
    "flanger": { "rate_hz": 0.25, "depth": 0.6, "fx_mix": 0.5,
                 "feedback": 0.5, "level_db": 3.0 },
    "phaser":  { ... },
    "chorus":  { ... }
  }
}
```

Le regole:

- **Salvataggio**: si scrivono tutti i set, non solo quello attivo. Il comando
  `save` (tasto `s`, **Salva** nella UI) riscrive l'intero blocco.
- **Cambio variante** (combo della UI, CC/trigger MIDI, tasti `k`/`p`/`w`):
  applica i parametri della variante scelta. Quelli della precedente restano
  salvati nel suo set.
- **Default** (`↺` nella UI, comando `defaults`): ripristina il set della
  **variante attiva**; tipo, on/off e gli altri set non si toccano.
- **Preset vecchi**: i parametri al primo livello del blocco restano validi e
  diventano il set del tipo attivo; gli altri tipi partono dai loro default. Al
  primo salvataggio il file passa al formato nuovo (i campi storici spariscono:
  una seconda copia puo' solo divergere).

I default per tipo sono scelti perche' il pedale sia riconoscibile appena lo si
sceglie, non perche' "va bene per tutti".

### Livelli: input vs output

`amp` ha due guadagni separati, perché agiscono su cose diverse:

| Campo | Cosa fa |
|---|---|
| `input_db` | gain **prima** del modello. Non è solo volume: il livello d'ingresso decide quanto satura lo stadio catturato, quindi alzarlo cambia il timbro (più compressione e armoniche). È il comando per "spingere" un ampli pulito. |
| `trim_db` | livello **dopo** il modello. Volume, e basta. |

`ir` ha `output_db`, il livello di uscita della cassa, e `taps`, quanti campioni
della IR vengono usati (default 2048, cioe' 42,7 ms). I tap si cambiano dal
file o dalla manopola **Tap** nella pedaliera; il costo della convoluzione li
segue (vedi [rt-setup](rt-setup.md)). Cambiare i tap ricostruisce il
convolutore, quindi il motore salva e si ri-esegue: la manopola manda il valore
solo al rilascio, non durante il trascinamento. Serve perché le catture
sono normalizzate in modo disomogeneo: due casse diverse possono uscire a
livelli molto diversi, e senza un livello qui si finisce per compensare col
volume dell'amplificatore, che ne cambia il carattere.

Tutti e tre sono in dB, `-24..+24` dalla UI. `trim_db` è il nome storico: il
vecchio "trim" era già il livello di uscita, quindi i preset esistenti
continuano a suonare uguali.

### audio (compatibilita' nel singolo preset)

I file preset possono ancora contenere un blocco `audio`: viene usato solo
avviando con `-p` **senza** blocco `audio` in `config/presets.json` (per esempio
un preset portabile). Con la config viva normale il blocco globale vince su
`device`, `period_frames` e `periods`.

| Chiave | Default | Note |
|--------|---------|------|
| `device` | `hw:XTONE` | PCM ALSA, **per nome** (l'indice cambia al boot) |
| `rate` | 48000 | **ignorato**: il motore usa sempre 48000 Hz |
| `period_frames` | 64 | frame per periodo |
| `periods` | 3 | periodi nel buffer |
| `gain_db` | 0.0 | gain master, dopo la catena |

Da riga di comando gli stessi valori si passano con `--device`, `--buffer`,
`--periods`, `--input` e `--output`; questi override valgono per l'avvio corrente
e **non** vengono persistiti.

### gate

| Chiave | Default | Note |
|--------|---------|------|
| `on` | false | |
| `threshold_db` | -55 | si apre sopra; si chiude sotto il 60% (isteresi ~4.4 dB) |
| `attack_ms` | 2 | vale per inviluppo e rampa di apertura |
| `release_ms` | 120 | vale per inviluppo e chiusura: lungo = tiene le code |

### comp

| Chiave | Default | Note |
|--------|---------|------|
| `on` | false | |
| `threshold_db` | -18 | |
| `ratio` | 3 | |
| `attack_ms` / `release_ms` | 10 / 150 | |
| `makeup_db` | 3 | |

### drive

Chiavi comuni: `on` (default false) e `type` (`fuzz` di default, oppure `klon`,
`tubescreamer`). I parametri stanno in `params.<tipo>`; `amount` e' 0..1, `tone`
0..1.

| Tipo | `amount` | `tone` | `level_db` | `blend` | `mid_db` | `low_db` |
|------|----------|--------|------------|---------|----------|----------|
| `fuzz` | 0.15 | 0.50 | 0 | 0.40 | 4.0 | 5.0 |
| `klon` | 0.30 | 0.55 | 0 | 0.40 | 4.0 | 0 |
| `tubescreamer` | 0.30 | 0.50 | 0 | 0.40 | 4.0 | 0 |

`blend` e `mid_db` sono usati dal klon, `low_db` dal fuzz: i campi che un tipo
non usa restano comunque nel suo set, cosi' cambiare tipo e tornare indietro non
perde le regolazioni. Il fuzz tiene i valori storici del boost; klon e
tubescreamer partono piu' spinti perche' il loro clipping e' piu' dolce.

L'ottava del fuzz (`octave`/`octave_on`) è stata rimossa: un preset che la
contiene non si rompe, i due campi vengono ignorati con un avviso su stderr e
spariscono al primo salvataggio.

### filter (wah)

Blocco fisso **prima del drive**: è una seconda istanza di `ModSlot`, sempre
presente in catena, con il solo tipo **wah** (filtro a stato variabile comandato
dal pedale).

Il tipo non è più configurabile. Un preset vecchio con `type: "whammy"` o con
`range` non fa fallire il caricamento: il filter resta wah e i due campi vengono
ignorati con un avviso su stderr. Al primo salvataggio vengono rimossi dal file.

Non ha un pulsante: `on` viene forzato a `false` in lettura e riscritto
`false` in salvataggio. In esecuzione si accende con l'auto-engage
dell'espressione oppure con un tasto MIDI assegnato alla riga `filter` di
`midi.json` (vedi `docs/midi.md`).

| Chiave | Default | Note |
|--------|---------|------|
| `on` | false | ignorato: il filter nei preset è sempre spento |
| `rate_hz` | 1.0 | non usato dal wah, esposto per completezza |
| `depth` | 0.5 | non usato dal wah |
| `q` | 3.0 | risonanza (il Q effettivo scende verso la punta) |
| `mix` | 1.0 | quanto bagnato (1 = 100% wet) |
| `low_hz` / `high_hz` | 350 / 2200 | estremi dello sweep |
| `position` | 0.5 | posizione del pedale 0..1 |

Il wah ha una **compensazione fissa di +3 dB** sul solo wet (`kMakeup` in
`ModSlot::process_wah`, lo stesso valore del makeup del drive): il bandpass a
`mix: 1` perde in media 3-7 dB sul segnale della chitarra a seconda di nota e
posizione, e il boost legato a Q non bastava. A `mix: 0` non cambia nulla.

Se il blocco manca valgono i default; `filter` è comunque in catena e spento.

Nota sull'auto-engage: la sua polarità è separata da `filter.position` e vive in
`midi.json` (`wah_autoengage.invert`) oppure nel blocco `autoengage` di
`presets.json`. Con `invert: true` (il valore attuale della config viva) il
filter si accende verso il **tacco**, come il wah. Non è una regola del motore:
è una scelta della mappa.

### mod

Chiavi comuni: `on` (default false), `type` (`tremolo`, `univibe`, `flanger`,
`phaser`, `chorus`) e `position` (`pre_amp` di default o `post_ir`: dove sta il
mod nella catena). I parametri stanno in `params.<tipo>`.

| Tipo | `rate_hz` | `depth` | `fx_mix` | `feedback` | `level_db` |
|------|-----------|---------|----------|------------|------------|
| `tremolo` | 4.5 | 0.60 | 0.50 | 0.00 | 0.0 |
| `univibe` | 1.0 | 0.60 | 0.50 | 0.00 | 3.0 |
| `flanger` | 0.5 | 0.60 | 0.50 | 0.35 | 3.0 |
| `phaser` | 0.8 | 0.60 | 0.50 | 0.20 | 3.0 |
| `chorus` | 0.6 | 0.60 | 0.50 | 0.00 | 3.0 |

`fx_mix` e `feedback` non sono usati dal tremolo (restano a 0.5/0); `feedback`
e' usato da flanger e phaser, non dal chorus. `level_db` e' il livello d'uscita
dello slot (-24..+24 dB).

Il **chorus** e' ispirato al BOSS CE-2: due linee di ritardo modulate in
**opposizione di fase** (una allunga mentre l'altra accorcia), 6 ms di ritardo
centrale con una corsa di ±3,5 ms a `depth: 1`, mix fisso 50/50 e nessuna
retroazione. L'antifase e' quella che apre il segnale: con la chitarra identica
sui due canali le due copie si muovono in sensi opposti. Il wet passa da un
passa-basso a 6 kHz (il colore del BBD) e da un passa-alto a 200 Hz (le code
sulle basse fanno fango). Con `position: "pre_amp"` il modello d'ampiezza e'
mono, quindi le due copie si sommano e si sente il chorus mono classico; con
`post_ir` resta lo stereo, se a valle c'e' una catena stereo (delay, riverbero).
`feedback` non fa niente su questo tipo, come su tremolo: il pedale originale
non ce l'ha.

Misurato: a rumore bianco il chorus perde **-4,9 dB** con i default (il mix
50/50 da solo costa gia' ~3 dB), quindi il `+3 dB` di default lo lascia nella
stessa fascia degli altri tipi invece di farlo sparire. Sulle note basse la
perdita e' maggiore (fino a ~-7 dB a 110 Hz) perche' il ritardo attraversa un
annullamento di fase: e' il "movimento" del chorus sulle basse, non un errore di
livello. Chi lo vuole pari pari al dry alza `level_db`.

Il **tremolo si normalizza da solo**: il livello in uscita resta lo stesso a
ogni `depth` (la correzione compensa esattamente il calo di valore quadratico
medio, `1 - d + 0.375·d²`). Muovere `depth` cambia la profondita'
dell'oscillazione, non il volume. Il prezzo e' il picco: a `depth: 1` il
segnale arriva a ~+4,3 dB di cresta, quindi su un preset gia' al fondo scala
conviene togliere un dB dal volume globale. A `depth: 0` la correzione vale 1
e non cambia nulla.

`level_db` e' la compensazione manuale per gli altri tre tipi, che perdono
livello a seconda del mix e della frequenza (misurato: -1,8..-5,9 dB con i
default). E' un guadagno applicato a valle dell'effetto, indipendente dal
tipo: +3 dB a `fx_mix: 0.5` e' il valore che pareggia univibe, flanger e
phaser fra loro senza rimbombare sulle basse.

Il **wah non e' piu' un tipo di mod**: sta nel blocco `filter`. Un preset vecchio
con `mod.type: "wah"` viene letto come tremolo spento, senza fallire.

`mod.position` si applica **al caricamento del preset**, perche' la catena si
costruisce all'avvio. Dal vivo il comando `set` con `slot:"mod"` e `position`
salva il preset e lo ricarica (~300 ms), come il cambio di un file amp/IR. Un
`position` numerico nei preset vecchi (era la posizione del pedale wah) viene
ignorato.

### amp / ir

| Chiave | Default | Note |
|--------|---------|------|
| `amp.file` | vuoto | modello `.nam`; se manca, lo slot e' un gain muto |
| `amp.slim` | 0.49 | sotto 0.5 il modello puo' usare il sottomodello lite |
| `amp.trim_db` | 0 | trim sopra al gain dichiarato dal modello |
| `ir.file` | vuoto | WAV della cassa |
| `ir.taps` | 2048 | limite di tap della convoluzione |

`amp` e `ir` vengono applicati solo se `on` e `file` sono valorizzati: altrimenti
lo slot non esiste nella catena (o e' un passthrough) e i parametri restano
dichiarativi.

### delay

Chiavi comuni: `on` (default false) e `mode` (`stereo`, `ping_pong`,
`ping_pong_stereo`; dal vivo si cicla con `p`). I parametri stanno in
`params.<modo>`; `time_ms` vale 1 ms..2 s, `feedback` 0..0.95, `tone` e' il
filtro nel loop (0 = 800 Hz, 1 = 12 kHz).

| Modo | `time_ms` | `feedback` | `mix` | `tone` |
|------|-----------|------------|-------|--------|
| `stereo` | 350 | 0.35 | 0.25 | 0.50 |
| `ping_pong` | 400 | 0.42 | 0.25 | 0.45 |
| `ping_pong_stereo` | 450 | 0.45 | 0.30 | 0.45 |

Il ping-pong parte piu' lungo e con piu' retroazione perche' e' un effetto piu'
largo; il ping-pong stereo alza anche il mix, perche' la retroazione incrociata
da sola lo rende meno presente.

Il **delay si normalizza da solo** come il tremolo: il mix e' un crossfade che
attenua il dry di `(1 - mix)` (a mix 0.25 sono gia' -2.5 dB prima degli echi),
quindi lo slot divide l'uscita per la radice della potenza media attesa,
`(1 - mix)² + mix² / (1 - fb²·h2)` (spettro bianco; `h2` e' il guadagno di
potenza del passa-basso del tono). A regime il livello resta quello d'ingresso a
ogni mix e feedback, e il segnale diretto non cala piu' (a mix 0.25 scende solo
~0.5 dB invece di 2.5); con i default il guadagno di normalizzazione e' ~+2 dB
(+2.3 nel ping-pong stereo), quindi gli echi salgono un po'. A `mix: 0` la
correzione vale 1.

### reverb

| Chiave | Default | Note |
|--------|---------|------|
| `on` | false | |
| `mix` | 0.25 | |
| `size` | 0.55 | |
| `damp` | 0.45 | |

### stats

`true` stampa ogni 5 s blocchi elaborati, xrun e tempo massimo per blocco.
Default: silenzioso, parla solo se qualcosa non va.

## Opzioni generali in presets.json

`config/presets.json` non è solo la mappa degli slot: contiene anche le opzioni
globali, valide per tutti i preset. Le scrive la web UI con **Salva opzioni**
(comando `save_options`); il tasto `s` aggiorna le stesse chiavi quando salva un
preset. Il deploy **non** sovrascrive questo file.

| Blocco | Chiavi | Note |
|--------|---------|------|
| `audio` | `device`, `buffer`, `periods`, `input`, `output` | interfaccia audio usata dal motore |
| `nam` | `full` | **Run A2 Full**: usa il sottomodello più grande invece del lite |
| `gate` | `threshold_db`, `attack_ms`, `release_ms` | parametri del gate globale |
| `autoengage` | `threshold`, `release_threshold`, `engage_ms`, `release_ms` | auto-engage del wah |
| `boost` | `on`, `db` | boost di fine catena |
| `eq` | `on`, `gains`, `input_db`, `volume_db` | EQ grafico globale a 5 bande + input trim e volume globali |
| `tuner` | `reference_hz`, `transpose` | accordatore: riferimento del La4 e trasposizione della lettura |
| `looper` | `autostart`, `autostart_threshold_db`, `max_seconds` | looper: attesa della prima nota e durata massima |

### nam

Opzione globale **Run A2 Full**, spenta di default. Con `full: true` il motore
carica i modelli A2 con `slim = 1.00`, cioè il sottomodello più grande, e
**ignora** lo `slots.amp.slim` del preset (che resta nel file: spegnendo
l'opzione si torna al valore del preset senza risalvare niente).

```json
"nam": { "full": false }
```

Il costo è reale: il full richiede diverse volte la CPU del lite, quindi è
**sconsigliato su Pi Zero 2W e Pi 3B**. È pensato per laptop e desktop. Si
cambia da **Impostazioni → Modelli & IR / TONE3000 → Motore NAM**, e il cambio
ricarica il motore (il modello è già in memoria: leggerlo a metà non ha senso).
Nello stato live (`/api/state`) il blocco `nam` riporta sia il flag sia lo
`slim` effettivamente in uso.

### audio

Interfaccia audio globale, usata dal motore all'avvio e modificabile dalla web
UI (**Impostazioni → Interfaccia audio → Applica**). E' l'ultimo elemento di
sistema configurabile senza ricompilare.

```json
"audio": {
  "device": "hw:XTONE",
  "buffer": 64,
  "periods": 3,
  "input": 0,
  "output": 0
}
```

| Chiave | Default | Note |
|--------|---------|------|
| `device` | `hw:XTONE` | PCM ALSA, per **nome** (`hw:XTONE`, `hw:CARD=XTONE,DEV=0`, `plughw:...`, `default`) |
| `buffer` | 64 | frame per periodo, 16..2048 (clamp) |
| `periods` | 3 | periodi nel buffer, 2..8 (clamp) |
| `input` | 0 | canale di cattura usato come ingresso: 0 = L, 1 = R (0..1) |
| `output` | 0 | canale di uscita: 0 = stereo L/R, 1 = mono sul canale 1, 2 = mono sul canale 2 (0..2) |

Con `output` 1/2 il loop di playback fa il mix mono `(L+R)/2`, lo scrive sul
canale scelto e azzera l'altro; con 0 l'uscita resta lo stereo della catena.

Il **rate non e' configurabile**: tutta la catena (NAM, IR, delay, accordatore)
assume **48000 Hz**. Un device che accetta solo 44.1 kHz si indica con
`plughw:CARD,DEV` (es. `plughw:XTONE`): ALSA converte, il motore resta a 48 kHz.
Il valore `rate` eventualmente presente nei vecchi preset viene ignorato con un
avviso.

**Apertura e fallback**: il motore prova il device configurato, poi `default`,
poi `hw:XTONE` (i doppioni si saltano). Se uno dei successivi si apre, il motore
suona e lo stato riporta `audio.fallback: true` con il device reale. Se **nessuno**
si apre, il motore resta attivo **senza audio** (modalita' offline): la web UI
resta raggiungibile, `/api/state` mostra `audio.open: false` con l'errore e da
Impostazioni si puo' correggere il device e premere **Applica**. Senza questa
modalita' systemd riavvierebbe il motore in loop e non ci sarebbe modo di
rimandare il reload dalla UI.

La scrittura e' fatta dalla web UI (`POST /api/audio`) in modo atomico (file
temporaneo + `os.replace`), con backup `config/presets.json.bak`. **Salva
opzioni** (comando `save_options`) e il tasto `s` riscrivono lo stesso blocco
quando salvano le altre opzioni globali.

### eq

EQ grafico **globale**, sempre presente in catena in fondo (dopo riverbero e
looper, prima del gain master/boost). A 0 dB è piatto e trasparente.

| Chiave | Default | Note |
|--------|---------|------|
| `on` | true | on/off dell'intero blocco |
| `gains` | `[0,0,0,0,0]` | dB per banda, in ordine: 80, 250, 800, 2500, 8000 Hz |
| `input_db` | **0.0** | input trim globale, -24..+24 dB; guadagna l'ingresso **prima** della catena e si applica **sempre**, anche a EQ spento |
| `volume_db` | **+6.0** | gain master globale, -24..+24 dB; si applica **sempre**, anche a EQ spento, e si somma al boost |

Le bande sono un low shelf a 80 Hz, tre peaking a 250/800/2500 Hz (Q 0.7) e un
high shelf a 8000 Hz. I guadagni stanno fra -12 e +12 dB (passo 0.5). Se il
blocco `eq` manca valgono i default (acceso, piatto, input 0 dB, volume +6 dB):
è così che la config viva esistente continua a funzionare dopo l'aggiornamento.

L'input trim è indipendente da `eq.on`: agisce sul segnale che entra in catena
(quindi anche su gate, comp, drive e amp, non è solo un volume di uscita) con
guadagno `10^(input_db/20)`. Il volume globale è indipendente da `eq.on`: il
gain master è `10^(gain_db/20) * 10^(volume_db/20) * (boost ? 10^(boost_db/20) : 1)`.
Lo stato live espone `eq.input` e `eq.volume` (dB), `input_gain` e
`master_gain` (lineari), utili ai test.

Dal vivo il comando `{"cmd":"eq","on":bool}` accende/spegne, mentre
`{"cmd":"eq","band":0..4,"gain":dB}` cambia una banda,
`{"cmd":"eq","input":dB}` regola l'input trim (alias `input_db`) e
`{"cmd":"eq","volume":dB}` regola il volume globale, senza ricaricare il preset.
Per renderli permanenti serve **Salva opzioni** (o `s`): il motore li rilegge da
`presets.json` al prossimo avvio. `defaults` con `slot:"eq"` riporta anche
l'input trim a 0 dB e il volume a +6 dB.

### tuner

Blocco dell'accordatore, valido per tutti i preset. **Non** è un effetto della
catena: il motore analizza sempre il segnale **dry** (input prima di
gate/comp/filter/drive/...), quindi l'accordatore funziona anche con il preset
distorto o con l'uscita muta.

```json
"tuner": {
  "reference_hz": 440.0,
  "transpose": 0
}
```

| Chiave | Default | Note |
|--------|---------|------|
| `reference_hz` | **440.0** | frequenza del La4, 415.0..450.0 Hz (clamp); il valore 415.3 è il La4 un semitono sotto |
| `transpose` | **0** | semitoni, -6..+6; cambia **solo la lettura della nota**, non il suono |

Il riferimento effettivo usato per nota e cent è
`reference_hz * 2^(transpose/12)`. Due modi equivalenti per chi suona un semitono
sotto: `transpose: -1` con riferimento 440, oppure `reference_hz: 415.3` con
transpose 0. In entrambi i casi un La4 reale a 415.3 Hz viene letto come **A4 a
0 cent**; con `transpose: -1` e 440 Hz reali la lettura è **A#4 0 cent**.

Nota sulla gamma: la specifica iniziale indicava 430..450 Hz, ma chiedeva anche
che 415.3 Hz fosse utilizzabile; il limite inferiore effettivo è quindi 415.0 Hz.
Tutti i valori fuori intervallo vengono clampati dal motore e dalla UI.

`on` e `mute` **non** stanno in `presets.json`: dopo un riavvio (o un cambio
preset, che fa re-exec) l'accordatore riparte spento e non muto. È voluto: non
si deve restare in silenzio senza capire perché. I comandi live sono
`{"cmd":"tuner","on":bool}`, `{"cmd":"tuner","mute":bool}`,
`{"cmd":"tuner","reference_hz":float}` e `{"cmd":"tuner","transpose":int}`;
**Salva opzioni** scrive solo `reference_hz` e `transpose`. Se il blocco manca
valgono i default (440 / 0), quindi la config viva esistente continua a
funzionare dopo l'aggiornamento.

### looper

Opzioni del looper a fine catena, valide per tutti i preset. Il buffer è
preallocato all'avvio e `max_seconds` ne fissa la durata massima.

```json
"looper": {
  "autostart": false,
  "autostart_threshold_db": -42.0,
  "max_seconds": 60
}
```

| Chiave | Default | Note |
|--------|---------|------|
| `autostart` | **false** | con `true`, ● da fermo con loop vuoto mette il looper in **attesa** e la registrazione parte alla prima nota invece di partire subito |
| `autostart_threshold_db` | **-42.0** | soglia RMS dell'ingresso dello slot (dBFS), -90..0 (clamp); il trigger richiede due blocchi consecutivi sopra soglia |
| `max_seconds` | **60** | durata massima del loop in secondi, 1..120 (clamp); il buffer stereo è allocato in `prepare()` |

Con `autostart` **false** il comportamento è quello storico: ● da fermo
registra subito. Con `autostart` **true** lo stato live diventa `armed`
(`waiting` nella web UI) e non registra finché l'ingresso non supera la soglia;
un secondo tocco su ● annulla, ■ e ⌫ tornano a fermo. Se il blocco manca
valgono i default, quindi la config viva esistente continua a funzionare dopo
l'aggiornamento.

Dal vivo `{"cmd":"looper","action":"toggle|stop|clear"}` comanda il looper,
`{"cmd":"looper","autostart":bool}` e
`{"cmd":"looper","threshold_db":float}` cambiano le opzioni senza
ricaricare il preset (`autostart_threshold_db` è accettato come alias).
**Salva opzioni** (o `s`) scrive il blocco `looper`. Lo stato live espone
`looper.state` (`idle`, `rec`, `play`, `dub`, `armed`), `pos`, `len`, `max`,
`armed` (solo overdub quantizzato) e `autostart`, `threshold_db` (con
l'alias `autostart_threshold_db`).

## Copiare un preset fra due macchine

La web UI ha tre controlli accanto alla combo dei preset:

- **Esporta** — salva il preset selezionato come file `<nome>.json`
  (`GET /api/presets/download?name=<nome>`). Il file e' esattamente quello in
  `config/presets/`, quindi e' leggibile e modificabile a mano.
- **tendina "in slot N"** — sta *prima* del bottone e dice dove finira' il
  preset importato (`0..9`, oppure "solo file (fuori lista)"). Il default e' il
  primo slot libero. Sta a sinistra perche' e' la destinazione dell'azione che
  segue, non un'opzione del preset corrente.
- **Importa** — legge un `.json` dal disco e lo scrive in
  `config/presets/<nome>.json` (`POST /api/presets/upload`, con l'header
  `X-Filename`). Se il nome esiste gia' la UI chiede conferma e ripete la
  richiesta con `?overwrite=1`; senza conferma il server risponde 409.

Perche' serve la tendina degli slot: la combo dei preset elenca gli **slot**
(`slots` in `config/presets.json`), non i file presenti in `config/presets/`.
Un preset caricato senza slot resterebbe un file orfano, invisibile alla UI.
Con lo slot, il server scrive `slots[N] = "presets/<nome>.json"` (scrittura
atomica con `.bak`, come per il blocco `audio`) e chiede il **reload** al
motore, che tiene la tabella degli slot in memoria e la rilegge solo al
riavvio. Se il motore non risponde (modalita' solo UI) la risposta contiene
`reloaded: false` e un `warning`: lo slot si applica al prossimo avvio.
Sovrascrivere uno slot gia' occupato e' permesso e la risposta riporta in
`replaced` il file che c'era prima — utile per non perdere un preset per
sbaglio.

Sono endpoint pensati per un trasferimento manuale (Mac -> Pi, via WiFi o
chiavetta). **Cosa non trasportano**: il preset cita `models/<file>.nam` e
`irs/<file>.wav`, ma i file audio non sono nel JSON e non vengono copiati. Se
sull'altra macchina mancano, il preset si carica lo stesso e il motore avvisa
che il modello non c'e'. Modelli e IR si caricano a parte da
*Impostazioni > File*.

Nomi ammessi: solo basename con estensione `.json`, senza `/`, `\` o `..`; il
server rifiuta tutto il resto, cosi' un nome malevolo non puo' uscire dalla
directory dei preset.

## Cosa non e' un preset

- **La mappa MIDI** sta in `config/midi.json` e vale per tutti i preset. Un
  blocco `"midi"` dentro un preset viene ignorato con un avviso.
- **Il salvataggio con `s`** (o il bottone *Salva preset* della web UI) riscrive
  tutto lo stato live: on/off e parametri degli slot, `mod.position`, `filter`
  (parametri wah e sempre `on: false`). Nome e chiavi sconosciute restano
  intatti; i campi delle feature rimosse (`drive.octave`, `filter.type`,
  `filter.range`) vengono cancellati.
- **Il preset non si ricarica da solo**: vale quanto detto sopra, si legge
  all'avvio.

## Verifica che i parametri arrivino davvero

Il modo per non fidarsi (ci e' gia' sfuggito una volta: gate e comp leggevano i
valori dal JSON ma non li applicavano allo slot, che restava sui default):

```bash
./build/namzero-lite -p config/presets/vox_clean.json --print-config
```

Stampa `cfg.<slot>.<parametro>=<valore>` leggendo **dagli slot**, non dal Config
del parser. Il confronto con i file lo fa lo script:

```bash
python3 scripts/verify_presets.py            # usa ./build/namzero-lite
python3 scripts/verify_presets.py /percorso/binario
```

Per ogni preset controlla solo le chiavi presenti nel file (i default sono liberi
di cambiare), con tolleranza 1e-3 sui float, e dice quali parametri non sono
arrivati. Esce con 1 se qualcosa non torna. `--print-config` non apre il device
audio e non prende il lock: si puo' lanciare anche mentre si suona.

Per aggiungere un effetto nuovo: getter sullo slot, riga nella stampa di
`--print-config`, riga nella `MAPPING` dello script. Cosi' il controllo resta
automatico invece di essere un'ispezione a occhio.

## Sorgente di verità della config

Da quando la web UI salva i preset, **la config viva è quella sul Pi**: lui è la
sorgente di verità, il repo si allinea al Pi e non il contrario.

- `scripts/deploy.sh` **non sovrascrive** `config/` (preset, `presets.json`,
  `midi.json`): aggiunge solo i file nuovi. Il flag `PUSH_CONFIG=1` esiste ma si
  usa **solo su richiesta esplicita**.
- Gli allineamenti dovuti a cambi di struttura (nuovi campi, migrazioni) si fanno
  **puntualmente**, con modifiche mirate a entrambi i lati.
- Per riportare nel repo la config del Pi (senza i segreti WiFi/TONE3000):
  `rsync pi@<pi>:~/namzero-lite/config/presets.json config/` , `presets/` e
  `midi.json`. `config/wifi.json` e `config/tone3000.json` restano solo sul Pi.
