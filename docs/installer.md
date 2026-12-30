# Installer Debian (fase 1 MVP)

Un pacchetto, due modalita': `namzero-lite_<versione>_arm64.deb` per Raspberry
Pi OS Lite 64-bit e `namzero-lite_<versione>_amd64.deb` per un desktop Linux
(Ubuntu 24.04). Il binario e' lo stesso codice: cambia solo il modo in cui
viene avviato e dove vivono i dati. Sostituisce, per le installazioni "da
distribuire", il flusso `scripts/install.sh` + `scripts/deploy.sh` (che
restano validi per lo sviluppo sul checkout git). Il piano generale e' in
[INSTALLER_PLAN.md](../INSTALLER_PLAN.md).

## Installazione

```bash
sudo apt update   # indispensabile: liste vecchie danno 404 sui pacchetti Debian
sudo apt install ./namzero-lite_0.3.3_arm64.deb   # Raspberry Pi
sudo apt install ./namzero-lite_0.3.3_amd64.deb   # laptop Ubuntu
```

Sul Pi in modalità servizio si può evitare l'intero stack grafico (WebKit,
GTK, ffmpeg, ~250 MB) con `--no-install-recommends`; su arm64 le dipendenze
GUI sono già nei `Suggests`, non nei `Recommends`:

```bash
sudo NAMZERO_INSTALL_MODE=service apt install --no-install-recommends \
  ./namzero-lite_0.3.3_arm64.deb
```

Se in seguito si vuole aprire la finestra desktop sul Pi:
`sudo apt install python3-gi gir1.2-gtk-3.0 gir1.2-webkit2-4.1`.

In modalita' servizio l'installazione parte da sola: crea l'utente `namzero`,
il venv del bridge, applica le capability, abilita e avvia le unit. La web UI
risponde su `http://<ip-del-pi>:8080`. A differenza di `scripts/install.sh`
(che usa `/home/pi/namzero-lite` e l'utente `pi`), il pacchetto usa l'utente di
sistema `namzero`: `pi` resta solo l'utente autorizzato a `namzero-ctl`.

```bash
systemctl status namzero-lite namzero-web namzero-ble-bridge namzero-wifi
curl -s http://127.0.0.1:8080/api/state | jq '.audio'
sudo namzero-ctl is-active lite
```

Aggiornamento del solo pacchetto (con configurazione preservata):

```bash
sudo apt install ./namzero-lite_0.2.0_arm64.deb
```

Rimozione / purge:

```bash
sudo apt remove namzero-lite    # conserva /etc/namzero e /var/lib/namzero
sudo apt purge namzero-lite     # rimuove anche config, dati e venv
```

## Modalita': desktop o service

La scelta sta in debconf (`namzero-lite/install-mode`) e governa maintainer
script e unit. Il default dipende dall'architettura **calcolata nel config
script**, non nel template: su arm64 e' `service` (il Pi resta un apparecchio e
nessuno deve rispondere a domande via SSH), altrove `desktop`.

| Modalita' | Avvio | Config | Dati |
|---|---|---|---|
| `desktop` | menu applicazioni, GUI GTK+WebKit | `~/.config/namzero` | `~/.local/share/namzero` |
| `service` | systemd al boot | `/etc/namzero` (conffiles) | `/var/lib/namzero` |

Le due modalita' sono alternative: non c'e' un "entrambi". Il launcher viene
installato comunque, anche in modalita' servizio: su una macchina che gira come
servizio si puo' aprire `namzero-lite-gui --no-engine` e la finestra si collega
all'istanza gia' attiva, senza avviare un secondo motore.

Una versione precedente del pacchetto offriva anche `both`. Chi l'aveva scelta
viene migrato a `service` (i dati erano gia' in `/etc/namzero`), con un
messaggio nel log del postinst.

Cambio successivo:

```bash
sudo dpkg-reconfigure namzero-lite
```

Installazione non presidiata (CI, immagini, script):

```bash
sudo NAMZERO_INSTALL_MODE=service apt install ./namzero-lite_0.1.0_arm64.deb
```

`NAMZERO_INSTALL_MODE` ha la precedenza su debconf e viene letta dal `config`
script. Va impostata **dentro** una shell di root: `sudo VAR=x comando` non
propaga `VAR`, perche' sudo fa `env_reset`. Per questo `scripts/install-deb.sh`
usa `sudo sh -c "NAMZERO_INSTALL_MODE=... apt-get install ..."`.

### Perche' non basta `install-mode` nel template

Il doppio click su un `.deb` in Files lo passa a gnome-software/App Center con
`DEBIAN_FRONTEND=noninteractive`: la domanda non viene posta e vale il default.
Il `config` script calcola quindi un default sensato prima di chiedere, cosi'
un'installazione non presidiata sul Pi resta `service` e sul laptop diventa
`desktop`. Da terminale (`apt install ./file.deb`) la domanda viene posta.

## Modalita' desktop

Il launcher `/usr/bin/namzero-lite-gui` (Python 3 + GTK3 + WebKit2GTK,
nessuna dipendenza pip). Il titolo della finestra riporta la versione
installata (`namzero-lite v0.1.17`), letta da `/opt/namzero-lite/VERSION`:
serve a distinguere a colpo d'occhio una copia di sviluppo da quella
installata, che per il resto sono identiche.

Il launcher prepara al primo avvio un layout per-utente e avvia
motore e web server come processi figli:

```
~/.config/namzero/           config, copiata una volta da /etc/namzero
~/.local/share/namzero/      root dati = cwd del motore
    config -> ~/.config/namzero
    models/  irs/            (i .nam di fabbrica sono copiati al primo avvio)
~/.local/state/namzero/      namzero-lite-gui.log
```

Il motore apre `config/...`, `models/...` e `irs/...` con percorsi **relativi
alla propria working directory**, quindi la cwd e' la root dati; alla web UI si
passa `NAMZERO_ROOT=<root dati>` (in `web/server.py`, `APP` resta la directory
del pacchetto per gli asset statici). Nessun file di sistema viene scritto:
non servono il gruppo `namzero`, sudo o capability.

Dettagli utili:

- se la porta 8080 e' gia' in ascolto (servizio attivo), la GUI si collega a
  quella e non avvia un secondo web server;
- se il lock `/tmp/namzero-lite.lock` e' gia' preso, la GUI avvisa e non avvia
  un secondo motore;
- alla chiusura i figli ricevono SIGTERM e, dopo 3 s, SIGKILL: nessun orfano e
  il lock torna libero;
- `--no-engine` collega solo la UI (motore gia' attivo come servizio),
  `--debug` scrive su stderr.

## Layout installato

| Percorso | Contenuto |
|---|---|
| `/opt/namzero-lite/` | binario `namzero-lite`, `web/`, `scripts/`, `ble-bridge-py/`, `models/`, `docs/`, `venv/` (creato dal postinst) |
| `/opt/namzero-lite/config` | **symlink** a `/etc/namzero` (il motore usa path relativi `config/...`) |
| `/opt/namzero-lite/irs` | **symlink** a `/var/lib/namzero/irs` (dati utente) |
| `/opt/namzero-lite/irs-factory/` | IR di fabbrica incluse nel pacchetto (`*.wav`): il postinst le copia in `/var/lib/namzero/irs` se vuota, il launcher nella root per-utente |
| `/etc/namzero/` | config viva: `presets.json`, `midi.json`, `presets/*.json`, `wifi.json`, `tone3000.json` — tutti **conffiles** |
| `/etc/default/namzero` | conffile con `NAMZERO_CTL_USER` (default `pi`) |
| `/var/lib/namzero/` | dati utente: `irs/`, `models/`, `backups/`, `factory-defaults/` (creata dal postinst) |
| `/lib/systemd/system/` | `namzero-lite`, `namzero-web`, `namzero-ble-bridge`, `namzero-wifi`, `cpu-performance` |
| `/usr/local/sbin/namzero-ctl` | wrapper `start/stop/restart/is-active` per `lite|web|ble-bridge|wifi` |
| `/usr/bin/namzero-lite-gui` | launcher desktop (GTK3 + WebKit2GTK) |
| `/usr/share/applications/namzero-lite.desktop` | voce di menu applicazioni |
| `/usr/share/icons/hicolor/<N>x<N>/apps/namzero-lite.png` | icona, PNG a 16/24/32/48/64/128/256/512 px |
| `/etc/sudoers.d/namzero` | regola NOPASSWD per `namzero-ctl` (creata dal postinst) |
| `/etc/NetworkManager/dnsmasq-shared.d/namzero-lite.conf` | drop-in DNS per il nome dell'AP (creato dal postinst) |

`/etc/namzero` è di proprietà `root:namzero` con directory `0770` e file
`0660` **in modalità servizio**: il motore e la web UI girano come utente di
servizio `namzero` e devono poter salvare opzioni, preset e WiFi, ma la config
non è leggibile dagli altri utenti. Lo stesso utente è nei gruppi `audio` e
`bluetooth`. La directory `/opt/namzero-lite/models` è scrivibile dal gruppo
per gli upload dalla UI.

In modalità **desktop** `/etc/namzero` è invece `root:root` `0755/0644`:
esprime solo la configurazione di fabbrica, che il launcher copia nella home
dell'utente al primo avvio. Nessun utente di servizio viene creato, nessuna
regola sudoers, nessun drop-in DNS.

### Preset, modelli e IR in installazione

Il pacchetto include il set completo: **13 preset** gia' ordinati e con i
livelli regolati, i **14 modelli `.nam`** e le **95 IR `.wav`** che usano.

In installazione debconf chiede due cose:

| Domanda | Default | Significato |
|---|---|---|
| Installare preset, modelli e IR? | si' | no = non si copia niente |
| Sovrascrivere quelli gia' presenti? | **no** | no = si copiano solo i file mancanti |

Il default "non sovrascrivere" e' deliberato: un aggiornamento non deve
cancellare le modifiche fatte a mano. Con "si'" i file con lo stesso nome
vengono sostituiti, quelli con nomi diversi restano, e una copia dei preset
sovrascritti finisce in `/var/lib/namzero/backups/presets-<data>/`.

I preset del pacchetto stanno in due posti con ruoli diversi:

- `/etc/namzero/presets/` — la configurazione (conffiles), quella che l'utente
  puo' modificare;
- `/opt/namzero-lite/presets-factory/` — il set della distribuzione, da cui il
  postinst copia secondo le risposte. Se fossero la stessa directory non ci
  sarebbe niente da cui ricopiare dopo una modifica.

In modalita' desktop il postinst non tocca la home: lascia una **richiesta
one-shot** in `/var/lib/namzero/assets-refresh` che il launcher consuma al primo
avvio, con backup in `~/.local/share/namzero/backups/`. E' davvero una volta
sola: il launcher ricorda in `~/.local/state/namzero/assets-refresh.applied`
l'identita' del marker applicato, perche' il marker e' di root e l'utente non
puo' cancellarlo.

### Modelli e IR

Il pacchetto include **tutti** i file audio disponibili al momento della build,
perché senza di loro i preset non suonano:

- i modelli NAM di `models/` (`*.nam`, 14 file, ~4 MB), copiati in
  `/opt/namzero-lite/models`;
- le IR di `irs/` (`*.wav`, 93 file), copiate in
  `/opt/namzero-lite/irs-factory`. `irs/` è un symlink ai dati utente, quindi
  le IR di fabbrica vivono in una directory separata: `postinst` le copia in
  `/var/lib/namzero/irs` (modalità servizio) e il launcher in
  `~/.local/share/namzero/irs` (desktop), solo se la destinazione è vuota, per
  non sovrascrivere gli upload dell'utente.

I `.zip` presenti in `models/` e `irs/` sono **estratti durante la build**: i
`.nam` e i `.wav` che contengono finiscono nel pacchetto insieme agli altri.
(Nel repo attuale i due zip dei modelli contengono copie dei `.nam` già
presenti, quindi non aggiungono nulla; gli zip delle IR invece portano 84
varianti che prima non venivano distribuite.)

> **Due preset citano IR che non esistono.** `fenderish` usa
> `irs/celestion.wav` e `plexi` usa `irs/ir_lr_vp28.wav`: quei nomi non
> corrispondono a nessun file, né nel repo né sul dispositivo. Lo slot IR viene
> quindi saltato (il preset suona senza cassa) e la UI avvisa. Gli altri
> riferimenti dei preset ora risolvono tutti, incluso il modello Fender.
>
> `models/*.nam` e `irs/*.wav` stanno in git (servono alla build automatica
> delle release, vedi `.github/workflows/release.yml`); gli archivi `.zip`
> restano fuori dal repo. Per aggiungerne altri basta metterli in `models/` o
> `irs/` e rifare il pacchetto.

Se un preset cita un file che non esiste, il motore **non si ferma**: lo slot
ampli va in bypass, lo slot IR viene saltato, e la UI mostra l'avviso. Prima
usciva con errore e la web UI restava muta.

Nessun segreto reale è nel pacchetto: `wifi.json` e `tone3000.json` contengono
gli esempi del repo (`Casa-Esempio`, client id `...ESEMPIO...`).

## Build

Tutto in container: non serve `dpkg` né ALSA sull'host. Il binario viene
ricompilato con `cmake` (o riusato) prima di impacchettare.

Come viene compilata ciascuna architettura, e perché:

| Arch | Metodo | Tempo (Mac Intel) | Test |
|---|---|---|---|
| `amd64` | container `ubuntu:24.04` nativo | ~1 min | `ctest` eseguito |
| `arm64` | **cross** con `g++-aarch64` in container x86_64 | ~2 min | non eseguibile sull'host |
| `arm64` + `EMULATED=1` | container `debian:bookworm` arm64 via qemu | ~40 min | `ctest` eseguito |

Il default per arm64 è il cross. Il codice è scalare (nessuna intrinsics
NEON) e il toolchain usa glibc e libasound del sysroot bookworm, cioè le
stesse librerie dell'immagine di destinazione: il binario prodotto è
equivalente a quello emulato. Il percorso emulato resta disponibile per
quando servono i test in aarch64.

```bash
./scripts/build-deb.sh                    # arm64 (default: si lavora sul Pi)
ARCH=amd64 ./scripts/build-deb.sh         # .deb per il laptop
TARGETS=both ./scripts/build-deb.sh       # entrambe, in sequenza (release)
./scripts/build-deb.sh 0.2.0              # versione esplicita
FORCE_BUILD=1 ./scripts/build-deb.sh      # ricompila anche se il binario c'e'
SKIP_BUILD=1 ./scripts/build-deb.sh       # ripacchetta senza ricompilare
NAM_DIR=~/nam ./scripts/build-deb.sh      # abilita lo slot amp (core NAM)
```

Il default è **arm64** perché lo sviluppo avviene sulla Raspberry Pi: compilare
anche l'altra architettura a ogni giro raddoppia il tempo senza che nessuno la
usi. Alla release si lancia `TARGETS=both`, che costruisce amd64 e arm64 in
sequenza con lo stesso codice.

Il binario viene ricompilato anche se esiste già ma è **più vecchio dei
sorgenti**: senza quel controllo un pacchetto può contenere il motore di ieri
con la UI di oggi, e le funzioni nuove sembrano non avere effetto senza dare
nessun errore (è successo: vedi `_backup_file` e `input_db` nei commit di
dicembre).

Nota su qemu: `docker run --platform linux/arm64` su un host x86_64 non è
errore, ma il container viene eseguito in emulazione, non nativamente. È il
motivo per cui il cross conviene.

Il cross produce un binario legato alla glibc di bookworm: va bene per
Raspberry Pi OS bookworm e successivi, ma non partirebbe su release
precedenti. Accettato come compromesso.

Lo script:

1. compila (o riusa) `build-<arch>/namzero-lite` e, dove eseguibile, `ctest`;
2. crea la staging in `build-deb/root` (layout della tabella sopra);
3. genera `DEBIAN/control`, `conffiles`, `templates` e i maintainer script;
4. chiama `dpkg-deb --root-owner-group --build` nell'immagine della
   distribuzione di destinazione;
5. scrive `dist/namzero-lite_<ver>_<arch>.deb` e ne stampa control, conffiles,
   templates e layout.

### Dipendenze dichiarate

`Depends` contiene solo ciò che serve in entrambe le modalità. `libasound2`
è dichiarato come `libasound2 (>= 1.2.0) | libasound2t64` perché Ubuntu 24.04
ha rinominato il pacchetto (transizione t64) e senza l'alternativa il `.deb`
non sarebbe installabile sul laptop. GTK/WebKit (desktop) e
bluez/NetworkManager/dnsmasq (servizio) stanno nei `Recommends`: apt li
installa di default, ma nessuna delle due modalità trascina le dipendenze
dell'altra.

## Test in container arm64

```bash
./scripts/test-container.sh
SKIP_BUILD=1 ./scripts/test-container.sh   # riusa i .deb in dist/
KEEP_CONTAINER=1 ./scripts/test-container.sh
```

Lo script costruisce due pacchetti (versione base e `<base>+test1`), l'immagine
`docker/Dockerfile.test` (Debian bookworm arm64 + systemd) e avvia il container
con i flag richiesti da systemd:

```bash
--privileged --cgroupns=host \
-v /sys/fs/cgroup:/sys/fs/cgroup:rw --tmpfs /run --tmpfs /run/lock
```

I check (in `scripts/test-deb-inside.sh`) verificano:

- `apt install ./base.deb` e le dipendenze dichiarate;
- layout, symlink `config`/`irs`, venv, modelli, preset, sudoers, drop-in DNS;
- `systemctl is-active` di `namzero-lite`, `namzero-web`,
  `namzero-ble-bridge`; `namzero-wifi` può essere `inactive` senza hardware
  WiFi (in container non c'è `wlan0`);
- `curl /` → 200 e `curl /api/state` → JSON valido con
  `audio.open == false` e `audio.error` valorizzato (niente `/dev/snd`);
- `sudo -n namzero-ctl is-active lite` come utente `pi`;
- modifica di `presets.json` e di un preset, upgrade a `+test1` con
  `--force-confold` e verifica che i marker siano preservati;
- `apt remove`: config e `/var/lib/namzero` restano;
- `apt purge`: spariscono config, dati, sudoers, drop-in, unit, `/opt` e
  `namzero-ctl`.

### Esito atteso e limiti

In container l'audio ALSA non esiste: il motore resta attivo in modalità
offline, esattamente come su un Pi senza XTONE collegato. Non sono testabili:

- apertura reale di `/dev/snd` e latenza/xrun;
- USB audio (XTONE) e MIDI hardware (XTONE/G-Board);
- Bluetooth/BLE (serve un adapter e il pedale);
- WiFi/AP (serve `wlan0` e NetworkManager con hardware);
- governor `performance` e `setcap` (in container mancano `cpufreq` e i
  privilegi reali; il postinst non fallisce se non sono disponibili).

Il test verifica quindi packaging, permessi, config, servizi, API e ciclo
install/upgrade/remove/purge, non la qualità audio.

### Esito dell'ultima esecuzione

Ambiente: Docker su host x86_64, container `debian:bookworm` **arm64** (qemu),
systemd come PID 1. `./scripts/build-deb.sh` produce
`dist/namzero-lite_0.1.0_arm64.deb` (~712 kB) e la variante `0.1.0+test1` per
l'upgrade. `scripts/test-container.sh` (con `SKIP_BUILD=1`, stessi .deb) ha
riportato **tutti i check superati**:

```
OK   apt install ./base.deb
OK   symlink config -> /etc/namzero
OK   venv del bridge
OK   preset di default (>= 8)
OK   modello NAM di fabbrica
OK   conffiles registrati
OK   namzero-lite attivo
OK   namzero-web attivo
OK   namzero-ble-bridge attivo
OK   cpu-performance attivo
OK   namzero-wifi: active (hardware assente, accettato)
OK   GET / -> 200 (200)
OK   GET /api/state JSON valido
OK   audio.open == false senza /dev/snd
OK   sudo -n namzero-ctl is-active lite -> active
OK   versione aggiornata: 0.1.0 -> 0.1.0+test1
OK   presets.json conservato dopo upgrade
OK   preset slot conservato dopo upgrade
OK   /var/lib/namzero resta su remove
OK   /etc/namzero resta su remove
OK   /var/lib/namzero rimosso   (purge)
OK   sudoers rimosso           (purge)
OK   /opt/namzero-lite rimosso (purge)
RISULTATO: tutti i check superati
```

Avvisi attesi, non fallimenti: `systemd` risulta `degraded` nel container
(unit di sistema senza hardware, es. `NetworkManager-wait-online`), e `dpkg`
segnala che `/usr/local` non è vuota durante il purge. `namzero-wifi` risulta
attivo ma senza `wlan0`: non fa danni e non entra in restart loop.

## Maintainer script

- **preinst**: su upgrade ferma motore, web e bridge; **non** ferma il WiFi
  (non si perde la sessione SSH).
- **postinst**: crea utente/directory, sistema i permessi di `/etc/namzero`,
  salva la copia factory in `/var/lib/namzero/factory-defaults`, crea il venv
  e installa `dbus-fast` (prima le wheel in `/opt/namzero-lite/wheels`, poi
  PyPI), applica `setcap`, scrive sudoers e drop-in DNS, `daemon-reload`,
  abilita e riavvia le unit. È idempotente e non fallisce se systemd o la rete
  non sono disponibili.
- **prerm**: stop dei servizi (il WiFi solo alla rimozione).
- **postrm**: su `purge` rimuove sudoers, drop-in, `/var/lib/namzero`,
  `/etc/namzero`, venv e upload; su `remove` conserva config e dati.

## Problemi comuni

### La finestra si apre ma la UI non "si connette": niente preset, niente accordatore

Sintomo tipico: audio e MIDI funzionano, ma nella finestra i preset non
cambiano e l'accordatore resta fermo. Il motore e la web UI sono **due
processi separati**: se la UI mostrata non e' la nostra, il motore continua a
suonare da solo e sembra che "la web non si connetta".

La causa vista sul campo: **qualcosa d'altro occupava la porta 8080** (un
container, un altro server di sviluppo, un'istanza rimasta attiva). La vecchia
versione del launcher si limitava a verificare che la porta fosse *aperta* e si
collegava a quel processo, mostrandone la pagina.

Dal launcher attuale la porta viene verificata per **identita'**:
`GET /api/ping` deve rispondere
`{"app": "namzero-lite", "root": "<root dati>"}`.

| Cosa c'e' sulla porta | Comportamento |
|---|---|
| namzero-lite con la stessa root dati | riusa quel server (niente doppioni) |
| namzero-lite con dati diversi | passa alla porta successiva libera |
| qualunque altro servizio | passa alla porta successiva libera |
| porta libera | la usa |
| tutte occupate da 8080 a 8100 | pagina di errore con spiegazione |

La porta scelta e' nel log della GUI (`launcher: uso la porta N`) e nella
pagina di errore. Si puo' forzare con `namzero-lite-gui --port 9000`.

Diagnosi rapida:

```bash
ss -ltnp | grep 8080                    # chi occupa la porta
curl -s http://127.0.0.1:8080/api/ping  # e' nostro?
tail -n 40 ~/.local/state/namzero/namzero-lite-gui.log
```

### Avvisi at-spi e dconf, e l'avvio con `sudo`

```
couldn't connect to accessibility bus ... /root/.cache/at-spi/bus_0: Permission denied
/etc/dconf/db/site: No such file or directory
```

Non sono errori di namzero-lite: sono avvisi di GTK quando l'app gira fuori
da una sessione desktop completa. Il percorso `/root/...` e' l'indizio che
conta: la GUI stava girando **come root**.

Avviare la GUI (o il motore) con `sudo` non funziona, e non e' un caso
limite da aggirare: da root succedono tre cose sbagliate insieme.

1. `HOME` e' `/root`, quindi la config finisce in `/root/.config/namzero`: una
   copia nuova dalla factory, con `device: hw:XTONE`. Il motore apre un device
   diverso da quello che hai configurato tu e, se non c'e', resta in
   **modalita' offline**: finestra normale, preset che cambiano, ma nessun
   suono.
2. `XDG_RUNTIME_DIR` e il bus di sessione non portano a PulseAudio/PipeWire
   dell'utente: anche un device `default` puo' non aprirsi.
3. si scrivono file di proprieta' di root nella home sbagliata, e gli avvisi
   at-spi/dconf qui sopra sporcano il log.

Per questo **entrambi i binari rifiutano di partire come root**, con un
messaggio che spiega il perche' e come rimediare:

```
$ sudo namzero-lite-gui
namzero-lite-gui: non va avviata come root.

Togli il sudo: e' sufficiente
  namzero-lite-gui
...

$ sudo /opt/namzero-lite/namzero-lite
errore: namzero-lite non va eseguito come root.
...
```

Non c'e' una variabile per forzare l'avvio da root: non e' una limitazione da
aggirare, e' un uso sbagliato. `--help` resta disponibile anche da root, per
non dover togliere `sudo` solo per leggere l'uso.

Non serve `sudo` per suonare: le capability realtime sono gia' sul binario
(`setcap` nel postinst). Il servizio systemd gira con `User=namzero`, quindi
non tocca questo controllo: e' il modo giusto per farlo partire senza login.

### "Non si sente nulla" senza nessun errore

Se la finestra funziona e i preset cambiano ma l'audio tace, il motore e' in
modalita' offline. Dall'0.1.2 la web UI lo dice con una **barra rossa** in cima
alla pagina, con il device che ha fallito e il motivo (es.
`hw:XTONE: capture: No such device`), piu' un link a *Impostazioni >
Interfaccia audio*. La barra sparisce da sola appena l'audio torna su.

Per la diagnosi da terminale:

```bash
curl -s http://127.0.0.1:8080/api/state | python3 -m json.tool | grep -A6 audio
grep -iE "apertura|nessun device" ~/.local/state/namzero/namzero-lite-gui.log
```

## Limiti noti / fase 2

### In questa versione

- **I tasti `0`-`9` della UI coprono dieci slot**; i Program Change arrivano a
  127 (tutti i valori MIDI) sul canale configurato, quindi una pedaliera che li
  manda raggiunge qualunque preset. La G-Board ne ha otto tasti: con lei si
  arriva all'ottavo slot.
- **TONE3000 è già configurato.** Il pacchetto include il `client_id`
  dell'applicazione di namzero-lite (una publishable key, non un segreto) e il
  `redirect_uri` è registrato sull'app: il login funziona senza toccare nulla.
  Chi vuole una propria applicazione cambia `config/tone3000.json`.
- **I file audio assenti dai preset non si possono inventare.** Alcuni preset
  citano `models/FNDR-BFSR-VB-Edge-WRM2-CAB-FREE.nam`, `irs/celestion.wav`,
  `irs/ir_lr_vp28.wav`, `irs/ir_lr_cl.wav`, che non sono nel repo: lo slot va in
  bypass (o viene saltato) e la UI avvisa. Vanno aggiunti a mano in `models/` e
  `irs/` e la build successiva li include.


- Non c'è ancora un repository APT (`dists/`): l'upgrade è `apt install
  ./nuovo.deb`, non `apt upgrade`.
- Le wheel di `dbus-fast` non sono vendute nel `.deb`: senza rete il bridge
  resta non configurato (il resto funziona). Aggiungere `packaging/wheels/*.whl`
  abilita il ramo offline già implementato.
- I preset personali e i modelli caricati dalla UI vivono ancora sotto
  `/etc/namzero` e `/opt/namzero-lite/models`; la separazione completa in
  `/var/lib/namzero` richiede di rendere configurabili i path del motore.
- `NAMZERO_CTL_USER` è fisso a `pi` come default; se il Pi usa un altro utente
  va cambiato in `/etc/default/namzero` (conffile) e il pacchetto va
  reinstallato/reconfigured per aggiornare sudoers.
- Firma del pacchetto, `lintian`, `debhelper`/`dpkg-buildpackage`, rollback e
  publishing su GitHub Releases sono fuori dall'MVP.
- Test su Raspberry Pi reale (audio, USB, BT, WiFi, reboot) ancora da fare.
