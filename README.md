# namzero-lite

Motore audio realtime per chitarra su Raspberry Pi Zero 2W con XSONIC XTONE come
interfaccia audio di default (ora **configurabile dalla web UI**): modelli NAM
*lite*, catena a slot fissi con bypass, controllo MIDI da footswitch.

Il piano di progetto completo è in [PLAN.md](PLAN.md). Dettagli su
[preset e parametri](docs/presets.md), [controllo MIDI](docs/midi.md),
[bridge BLE MIDI](docs/ble.md), [G-Board](docs/g-board.md), [macOS](docs/macos.md),
[Windows](docs/windows.md) e [tuning del sistema](docs/rt-setup.md).

**Stato**: catena completa e suonabile, su Pi e su macOS; su Windows c'è il
pacchetto portabile (motore nativo WASAPI + UI nel browser, vedi
[docs/windows.md](docs/windows.md)). Preset a slot
modificabili dalla web UI (nuovo/rinomina/elimina), MIDI in `midi.json` con
tabella e **learn** in Impostazioni, XTONE + G-Board (CC 50-57 = effetti e LED;
i Program Change fanno preset o effetti legacy secondo i due flag `gboard.*`) +
Chocolate via BLE.

## Cosa c'è già

**Audio**
- I/O ALSA full-duplex su XTONE (default) o su qualunque PCM ALSA scelto dalla
  UI; periodo e periodi configurabili (default 64 frame @ 48 kHz)
- **Interfaccia audio configurabile** in Impostazioni: elenco device da
  `aplay -l`, PCM manuale, buffer 16..2048, periodi 2..8, canale d'ingresso 0/1,
  canale di uscita (stereo L/R oppure mono su canale 1/2), **Applica** = salva
  in `presets.json` + reload. Rate interno **fisso 48 kHz**
  (per device solo-44.1k si usa `plughw:CARD,DEV`). Se il device non si apre:
  fallback `default` -> `hw:XTONE`, poi modalita' offline senza crash loop, cosi'
  la UI puo' correggere ([docs/web.md](docs/web.md))
- Thread realtime: `SCHED_FIFO`, `mlockall`, nessuna allocazione nel loop; recupero
  automatico dagli xrun e statistiche
- Catena a slot fissi con bypass in crossfade di 5 ms (anti-click)
- Gate e comp applicati davvero dai parametri; **gate globale** in `presets.json`
  (soglia bassa e release lungo, per non tagliare le code)
- Drive: `fuzz`, `klon` (blend col pulito), `tubescreamer`, con amount,
  tone, blend, level, mid, low. **Ogni tipo ha il suo set di parametri e i
  suoi default**: cambiando tipo si carica quello, e si ritrova tornando
  indietro (vedi [docs/presets.md](docs/presets.md)).
- Filter: **wah** fisso **prima del drive**, acceso dall'auto-engage del pedale
  o da un tasto MIDI se gli si assegna un CC nella tabella (riga `filter`, con
  Learn). Il tipo non e' piu' configurabile: i preset vecchi con il whammy
  vengono letti come wah con un avviso.
- Mod: tremolo, univibe, flanger, phaser, chorus (stile CE-2, in antifase), in
  posizione `pre_amp` o `post_ir`, con un set di parametri e default propri per
  ogni tipo
- Delay a tre modi (stereo, ping-pong, ping-pong stereo), con un set di
  parametri per modo, e riverbero
- Boost di volume a fine catena in dB assoluti (default +6 dB), da CC 44 o tasto 8 del G-Board
- **EQ globale a 5 bande** (rack "Opzioni generali"): low shelf 80 Hz, peaking
  250/800/2.5k, high shelf 8k, -12..+12 dB; in fondo alla catena, salvato in
  `presets.json` con **Salva opzioni**
- **Run A2 Full** (opzione globale in `presets.json → nam.full`, default spento):
  fa girare il sottomodello **full** dei modelli A2 invece del lite, ignorando
  lo `slim` del preset. Più qualità e più CPU: **sconsigliato su Pi Zero 2W e
  Pi 3B**, pensato per laptop e desktop. Si accende da Impostazioni → Modelli & IR
  e ricarica il motore.
- **Input trim globale** nello stesso rack (-24..+24 dB, default 0 dB): guadagna
  l'ingresso prima della catena, sempre applicato anche a EQ spento
- **Volume globale** nello stesso rack (-24..+24 dB, default +6 dB): gain master
  sempre applicato, anche a EQ spento, si somma al boost
- **Looper** a fine catena con **Autostart** opzionale (`looper.autostart` in
  `presets.json`, default spento): con il flag ON il tasto REC da fermo mette il
  looper in attesa (`waiting`) e la registrazione parte alla prima nota, quando
  l'ingresso supera la soglia RMS per due blocchi consecutivi
  (`looper.autostart_threshold_db`, default -42 dBFS). Con il flag OFF REC
  registra subito, come sempre
- **Accordatore** sul segnale **dry** (prima della catena): rilevatore
  YIN/autocorrelazione a ~15 Hz su finestre da 4096 campioni, nota/ottava/cent e
  confidenza; riferimento A4 415..450 Hz e transpose -6..+6 in `presets.json`;
  **Muto** con fade ~4 ms per accordare in silenzio. Modale grande nella web UI,
  aggiornata via SSE. Costo misurato sul Pi: ~1,0 ms per analisi (~1,5% di un
  core a 15 Hz) ([docs/web.md](docs/web.md))
- Tasti `+`/`-` per il volume dell'ampli (salvato nel preset con `s`)

**Preset**
- `config/presets.json`: **numero di slot libero** (nessun limite fisso: si
  aggiungono e tolgono preset), opzioni globali (gate, boost, auto-engage, EQ,
  volume, tuner, looper), `start_slot`. I tasti `0`-`9` coprono dieci slot; i
  Program Change tutti i 128 valori MIDI, quindi qualunque preset è
  raggiungibile da una pedaliera che li manda
- Combo preset nella web UI (lista da `GET /api/presets`), navigazione blu
  dell'XTONE su tutti gli slot; banner `[N] - file.json (modello.nam)`
- **Viste sintetiche** per suonare: **Stomp** (un blocco per effetto, spenti
  nello stesso colore molto desaturato, tap per accendere/spegnere; il filter
  e' solo indicatore) e **Preset** (tutti gli slot a blocchi con numero;
  quello in onda e' colorato, gli altri neutri; sceglierne uno porta alla
  stomp)
- **Nuovo / Elimina / Esporta / Importa** raccolti nel menu **⋯** accanto alla
  combo dei preset (su schermi stretti non ci stavano sulla riga). Il nuovo si
  crea **subito dopo** quello attivo, copiandolo (e il motore ci si sposta
  sopra); l'eliminazione chiede conferma, chiude il buco (gli slot successivi
  scalano) e conserva il file come `.bak`. Attenzione: creare in mezzo sposta
  gli slot successivi, quindi i Program Change della G-Board (PC 0-7 = slot
  0-7) puntano a un preset diverso finché non si riordina da *Impostazioni →
  Preset*
- **Esporta / Importa** il preset selezionato: trasferimento manuale fra due
  macchine. L'import sovrascrive il preset corrente, con backup
- **Tab Preset** in Impostazioni: elenco completo con Su/Giù/Rinomina/Cancella,
  conteggio degli slot liberi e avviso sui preset il cui file non esiste
- Salvataggio con `s` (on/off e trim dell'ampli), altri parametri intatti
- **`gear_type` dal modello**: se il `.nam` dichiara la cassa inclusa
  (`amp_cab`), la pedaliera lo dice e avvisa quando anche l'IR è accesa (la
  cassa verrebbe applicata due volte)
- Verifica dei preset con `--print-config` e `scripts/verify_presets.py`

**MIDI**
- XTONE: tre gruppi (A verde, B blu, C rosso) con CC diversi; espressione
  ascoltata su **CC 7/4/1** (tutti i gruppi); navigazione preset su CC 22/24/25
- **iCON G-Board**: 8 pulsanti e 8 LED in **Control/CC mode**: i pulsanti 1-4
  sono mod, 5-7 drive, 8 boost (CC 50-57). I Program Change 0-7 fanno i preset
  con `preset_pc: true`, altrimenti gli effetti legacy con `pc_effects: true`;
  il `config/midi.json` di esempio ha `preset_pc: false` e `pc_effects: true`.
  LED aggiornati in tempo reale; ognuno prende la nota della sua riga in
  Impostazioni → MIDI (`led`), e un effetto che non è mappato non ne accende
  nessuno ([mappa completa](docs/g-board.md))
- Selezioni radio spegnibili per mod, drive e delay (via CC; i PC-effetto
  legacy restano solo con `gboard.pc_effects: true` e `preset_pc: false`)
- **M-Vave Chocolate via BLE**: bridge Python separato (systemd) che scrive sulla
  socket del motore ([docs/ble.md](docs/ble.md))
- Ingressi multipli configurabili (`midi.json` → `devices`)
- Tutta la mappa in `config/midi.json`, modificabile senza ricompilare, e dalla
  tabella in **Impostazioni → MIDI** (canale, tipo CC/PC, numero, LED) con il
  pulsante **Learn**: preme Learn, preme il tasto fisico, la pagina compila i
  campi. Vale anche per il **filter/wah**, che oltre all'auto-engage
  dell'espressione si può accendere da un tasto ([docs/midi.md](docs/midi.md))

**Sistema**
- **Web UI** locale (porta 8080): pedaliera con manopole live, stato
  bidirezionale via **SSE** (`GET /api/events`, polling come fallback),
  accordatore modale a 10-20 Hz, salvataggio preset, upload NAM/IR e sezione
  **Interfaccia audio** con stato del device/fallback ([docs/web.md](docs/web.md)).
  Barra rossa quando l'audio è offline (device che non si apre), con device ed
  errore: prima il sintomo era solo "non si sente nulla"
- **TONE3000**: tre ricerche separate (amp head, amp & cab, IR) con il login
  fatto nel browser; la sessione si rinnova da sola e sopravvive ai riavvii,
  e i cookie del browser restano su disco (senza, il login veniva richiesto a
  ogni scelta del tono). `client_id` incluso nel pacchetto
- **Modalità desktop**: GUI nel menu applicazioni (GTK + WebKitGTK, niente
  Electron), config per utente in `~/.config/namzero`. Il titolo della finestra
  riporta la versione, e `/api/ping` la espone per chi non ha la finestra
- **WiFi**: reti note con priorità e **AP di fallback** (`namzero-wifi`). Se
  all'avvio nessuna rete nota è raggiungibile entro ~10 s avvia un hotspot
  WPA2 con DHCP condiviso; in AP ricontrolla ogni ~50 s e torna in STA appena
  ricompare una rete nota (una sola radio). Stato e credenziali AP in
  Impostazioni ([docs/web.md](docs/web.md))
- Servizi systemd per motore, bridge e web UI, governor persistente, capability
  (`install.sh`); G-Board e bridge sono opzionali
- Build sul Pi (`build.sh`) o **cross-compilazione dal Mac** in container
  (`cross-build.sh` + `deploy.sh`)
- Test: C++ (ctest, incluso `tuner_test` sul rilevatore), stress runtime
  (`test/ctl_stress.py`: ctl + SSE), test runtime G-Board
  (`test/gboard_cc_runtime.py`, `test/gboard_pc_runtime.py`), test audio web
  (`test/audio_web_test.py`: parsing `aplay -l`, validazione, API) e runtime
  (`test/audio_runtime.py`: salvataggio + reload sul Pi), decoder bridge
  Python, verifica preset, decisioni WiFi/AP (`test/wifi_manager_test.py`,
  dry-run senza `nmcli`)

## Prossimi passi

- **MIDI learn** per assegnare i CC dal pedale invece della mappa fissa.
- **Pagina di preset** per raggiungere dal pedale anche gli slot oltre l'ottavo
  (oggi i tasti e i Program Change coprono solo i primi).
- Cambio preset **a caldo** (~200 ms) al posto del ri-exec attuale (~300 ms).
- LED per gli altri slot (gate/comp/delay/reverb): oggi si assegnano a mano,
  uno alla volta, ma con 8 LED tutti presi non resta posto per un nono.

Dettaglio e milestone in [PLAN.md](PLAN.md).

## Installazione (macOS)

Stessa applicazione, stesso motore, stessa web UI: cambiano solo audio
(CoreAudio) e MIDI (CoreMIDI). Un `.app`, nessun `sudo`, nessun servizio.

```sh
./scripts/build-mac.sh      # compila e crea dist/namzero-lite.app + plugin AU/VST3
./scripts/install-mac.sh    # copia app e plugin per l'utente e prepara il venv
./scripts/package-mac.sh    # crea l'installer .pkg (app desktop + plugin AU/VST3)
```

Il pacchetto `.pkg` (`dist/namzero-lite-<versione>-macos-<arch>.pkg`) installa
in `/Applications` l'app desktop/standalone e in `/Library/Audio/Plug-Ins` i
plugin AU (`Components/namzero-lite.component`, per GarageBand/Logic) e VST3
(`VST3/namzero-lite.vst3`), ciascuno con la web UI incorporata e il proprio
server Python nel bundle. In GarageBand: riavvia, aggiungi il plugin a una
traccia (Audio Units → Effect → namzero → namzero-lite) e la finestra del
plugin mostra la GUI.

Al primo avvio macOS chiede il permesso **microfono** (serve: è l'ingresso
della chitarra) e, siccome il bundle è firmato ad-hoc, va aperto con click
destro → Apri. Dettagli, architettura del backend e verifiche fatte in
[docs/macos.md](docs/macos.md).

## Installazione (.deb)

Un solo pacchetto per **Raspberry Pi (arm64)** e **desktop Linux (amd64)**:
stesso binario e stesso codice, cambia solo la modalita' scelta
all'installazione.

```bash
sudo apt install ./namzero-lite_0.1.18_amd64.deb  # laptop Ubuntu
sudo apt install ./namzero-lite_0.1.18_arm64.deb  # Raspberry Pi
sudo apt install ./namzero-lite_0.2.0_arm64.deb   # upgrade, config preservata
sudo apt purge namzero-lite                       # pulizia completa
```

La modalita' si sceglie con debconf e si cambia quando serve:

```bash
sudo dpkg-reconfigure namzero-lite
```

- **desktop** — si apre dal menu applicazioni (`namzero-lite`), finestra GTK +
  WebKit; config e preset nella home dell'utente (`~/.config/namzero`,
  `~/.local/share/namzero`), nessun servizio di sistema. Default su amd64.
- **service** — apparecchio headless: utente `namzero`, config condivisa in
  `/etc/namzero`, dati in `/var/lib/namzero`, unit systemd, web UI su
  `http://<ip>:8080`. Default su arm64, quindi il Pi non fa domande.

Le due modalita' sono alternative. Il launcher e' installato in entrambi i
casi, quindi da una macchina in modalita' servizio puoi aprire la GUI a mano
(`namzero-lite-gui --no-engine`): si collega all'istanza gia' attiva senza
avviarne una seconda.

Installazione non presidiata (CI, script, immagini):

```bash
sudo NAMZERO_INSTALL_MODE=service apt install ./namzero-lite_0.1.0_arm64.deb
./scripts/install-deb.sh            # interattivo, sceglie il .deb piu' recente
./scripts/install-deb.sh --mode desktop dist/namzero-lite_0.1.0_amd64.deb
```

Layout: applicazione in `/opt/namzero-lite` (con `config` che punta a
`/etc/namzero`), configurazione factory in `/etc/namzero` come **conffiles**,
dati in `/var/lib/namzero` (modalita' servizio), unit in
`/lib/systemd/system`, launcher in `/usr/bin/namzero-lite-gui`, voce di menu in
`/usr/share/applications`, `namzero-ctl` in `/usr/local/sbin`. I segreti
(WiFi/TONE3000) restano gli esempi del repo.

Build e test in container (nessuna dipendenza dall'host):

```bash
./scripts/build-deb.sh                    # -> dist/namzero-lite_<ver>_amd64.deb
ARCH=arm64 ./scripts/build-deb.sh         # -> dist/namzero-lite_<ver>_arm64.deb
./scripts/test-container.sh               # Debian bookworm arm64 + systemd
```

Dettagli, tabella dei percorsi e limiti noti in
[docs/installer.md](docs/installer.md). Il flusso `build.sh`/`install.sh` qui
sotto resta valido per lo sviluppo sul checkout git.

## Build

Sul Pi:

```bash
sudo apt install -y build-essential cmake libasound2-dev
./scripts/build.sh        # compila e testa (niente sudo)
./scripts/install.sh      # capability, governor, servizi (sudo)
```

Dal Mac (cross-compilazione aarch64 in container, più veloce e senza OOM):

```bash
./scripts/cross-build.sh  # -> build-arm64/namzero-lite
./scripts/deploy.sh       # copia binario + config e riapplica setcap
```

`build.sh` non usa sudo; `install.sh` applica `cap_sys_nice,cap_ipc_lock`
all'eseguibile (così si suona senza sudo), mette il governor su `performance` e
installa la unit del bridge BLE. Una build fatta a mano con `cmake` è identica ma
**perde le capability**: il programma parte lo stesso e avvisa *"priorità
realtime non disponibile"*, con più probabilità di xrun a buffer piccoli. In quel
caso basta `./scripts/install.sh`.

`install.sh` installa anche `/usr/local/sbin/namzero-ctl` con
`/etc/sudoers.d/namzero`: da quel momento i servizi si gestiscono **senza
password di root**. È il flusso pensato per aggiornare il **solo binario** su
card distribuite a terzi:

```bash
sudo namzero-ctl stop lite
cp nuovo-binario ~/namzero-lite/build/namzero-lite
sudo namzero-ctl start lite
# anche: sudo namzero-ctl restart web | is-active ble-bridge
```

Lo script accetta solo `start|stop|restart|is-active` su
`lite|web|ble-bridge|wifi` (niente `sudo` generico) ed è root-owned. Se
`namzero-ctl` non c'è (install vecchia), il fallback manuale è
`setsid nohup ./build/namzero-lite >/tmp/namzero-lite.log 2>&1 </dev/null &`
(la web si riavvia con `pkill -f "[w]eb/server.py"`, systemd la rilancia).

## Uso

```bash
# elenco dispositivi
aplay -l; arecord -l

# slot mode: parte dall'ultimo slot usato (config/.last_slot)
./build/namzero-lite

# un preset specifico
./build/namzero-lite -p config/presets/vox_clean.json

# senza privilegi realtime (solo per test a buffer grandi)
./build/namzero-lite --no-rt --buffer 256

# interfaccia audio da riga di comando (override dell'avvio, non persistito)
./build/namzero-lite --device plughw:XTONE --buffer 128 --periods 4 --input 0 --output 0
```

Statistiche ogni 5 secondi: blocchi elaborati, xrun, tempo massimo di
elaborazione del blocco.

## Opzioni

| Opzione | Default | Note |
|---------|---------|------|
| `--device` | `hw:XTONE` | PCM ALSA (capture e playback sullo stesso device); vince su `presets.json` |
| `--rate` | `48000` | legacy: il motore usa sempre 48000 Hz |
| `--buffer` | `64` | frame per periodo, 16..2048 |
| `--periods` | `3` | periodi nel buffer, 2..8 |
| `--input` | `0` | canale di cattura usato come ingresso (0 = L, 1 = R) |
| `--output` | `0` | uscita: 0 = stereo L/R, 1 = mono sul canale 1, 2 = mono sul canale 2 |
| `--gain` | `0.0` | dB sul master |
| `--prio` | `80` | priorità FIFO del thread audio |
| `--no-rt` | off | non impostare priorità realtime |
| `-p, --preset` | — | carica un preset (altrimenti slot mode) |
| `--print-config` | off | stampa i valori effettivi e esce (verifica) |

## Tuning del sistema

Vedi [docs/rt-setup.md](docs/rt-setup.md) e `scripts/setup_pi.sh`.
