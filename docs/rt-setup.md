# Tuning realtime del Raspberry Pi Zero 2W

Obiettivo: nessun xrun a 64 frame (1,33 ms) con la catena completa.

## 1. Sistema di base

- Raspberry Pi OS **Lite 64-bit** (aarch64). Il Zero 2W lo supporta ed è più
  veloce del 32-bit sui calcoli in virgola mobile.
- Scrivi l'immagine con Raspberry Pi Imager, imposta hostname, utente e SSH
  già in fase di scrittura.
- Aggiorna e installa il necessario con `scripts/setup_pi.sh`.

## 2. Kernel realtime

Due strade, in ordine di preferenza.

### A. Kernel PREEMPT_RT dai repo

```bash
uname -a                     # deve comparire "PREEMPT_RT" o "rt"
```


Se il kernel RT è disponibile nei repo della tua release:

```bash
sudo apt-get install -y linux-image-rt-arm64
sudo reboot
```

### B. Fallback senza kernel RT

Con il kernel standard si ottiene molto togliendo il Pi dalla gestione
"desktop" e isolando il core audio.

In `/boot/firmware/cmdline.txt` (una sola riga, aggiungi in coda):

```
isolcpus=3 nohz_full=3 rcu_nocbs=3 threadirqs
```

Note:
- `isolcpus=3` riserva il core 3 ai thread che ci si affinità esplicitamente.
  Deve combaciare con `CPUAffinity=3` nella unit systemd.
- `nohz_full=3` e `rcu_nocbs=3` riducono le interruzioni sul core isolato.
- `threadirqs` sposta la gestione degli interrupt su thread kernel, che possono
  essere spostati via da core 3.

Riattiva USB autosuspend a livello modprobe anche con `scripts/setup_pi.sh`
(crea `/etc/modprobe.d/namzero-usb.conf`).

## 3. Limiti di processo

`/etc/security/limits.d/99-audio.conf`:

```
@audio - rtprio 95
@audio - memlock unlimited
```

Richiede logout/login (o riavvio) per essere applicato al gruppo.

## 4. Ridurre il rumore di sistema

In `/boot/firmware/config.txt`:

```
# niente audio onboard, niente HDMI
dtparam=audio=off
hdmi_blanking=2

# opzionale: disabilita Bluetooth e WiFi in v1 (radio condivisa)
dtoverlay=disable-bt
dtoverlay=disable-wifi
```

Attenzione: disabilitando il WiFi perdi l'accesso SSH. Fai prima il debug in
rete, poi disabilita.

Altri accorgimenti:

```bash
# niente servizi inutili
sudo systemctl disable --now avahi-daemon cups bluetooth
sudo systemctl disable --now triggerhappy

# journal volatile, niente scritture continue sulla SD
sudo mkdir -p /etc/systemd/journald.conf.d
printf '[Journal]\nStorage=volatile\nRuntimeMaxUse=32M\n' | \
  sudo tee /etc/systemd/journald.conf.d/namzero.conf
```

## 5. Verifica

```bash
# priorità del thread audio (mentre gira)
pid=$(pgrep -f namzero-lite); chrt -p "$pid"

# temperatura e throttling
vcgencmd measure_temp
vcgencmd get_throttled      # 0x0 = nessun evento

# latenza del kernel (utile per scegliere buffer)
sudo apt-get install -y rt-tests
sudo cyclictest -m -Sp90 -i200 -h400 -l10000
```

`cyclictest` con `-Sp90` deve mostrare un massimo ben sotto i 1000 µs, meglio
sotto i 300 µs. Se il massimo è alto, il problema è quasi sempre il kernel o
le interruzioni, non il codice.

## 6. Rootfs read-only (fase M8)

Da fare solo quando il sistema è stabile, perché rende scomodo modificare i
file. Serve a proteggere la SD da spegnimenti bruschi.

```bash
sudo apt-get install -y overlayroot
# /etc/overlayroot.conf:  overlayroot="tmpfs"
sudo reboot
```

I file scritti dopo il boot finiscono in RAM e si perdono al riavvio: preset e
config vanno tenuti su una partizione separata o sincronizzati a mano.

## 7. Diagnostica rapida

Invece di controllare i sintomi uno per uno, `scripts/audio-tune.sh` legge
insieme le cose che contano e le interpreta:

```bash
./scripts/audio-tune.sh           # solo diagnosi, non tocca nulla
```

Il referto copre:

- **alimentazione**: i bit di `vcgencmd get_throttled` decodificati, distinguendo
  le condizioni *attive adesso* da quelle *avvenute in passato*. Un
  under-voltage attivo abbassa la frequenza e rallenta tutto: ingrandire il
  buffer non compensa, perché non è un problema di tempo per blocco ma di clock;
- **motore**: device, buffer in uso, latenza del buffer in ms, priorità e
  memoria bloccata del thread audio;
- **xrun e picchi**: somma degli xrun e distribuzione dei "max blocco";
- **bridge BLE**: quante discovery sono fallite. Su Pi 3 WiFi e Bluetooth
  condividono il chip: una scansione continua mentre l'audio arriva via WiFi
  crea picchi reali;
- **timer di manutenzione** (`apt-daily`, `logrotate`, `rpi-zram-writeback`,
  `man-db`) che fanno I/O mentre suoni.

La riduzione delle interferenze software è a parte, perché cambia lo stato del
sistema:

```bash
./scripts/audio-tune.sh apply     # disattiva i timer (e opzionalmente il BLE)
./scripts/audio-tune.sh revert    # annulla
```

`apply` chiede conferma prima di ogni modifica e non tocca l'alimentazione, che
è hardware: se `get_throttled` non è `0x0` nessuno script può risolverlo.

### Quanto costa la IR (misurato su Pi 3 B)

Su Pi 3 B con XTONE a 128 frame, il costo della catena si ripartisce così
(percentuale di un core A53 a 1.2 GHz, misurata con `/proc/<pid>/stat`):

| Configurazione | CPU |
|---|---|
| catena completa (`toneking_big`, IR 2048 tap) | 85,8% |
| solo IR spenta | 44,6% |
| solo amp (NAM) spento | 54,9% |
| solo reverb spento | 78,2% |
| solo drive spento | 84,3% |

Quindi: **IR ≈ 41%**, amp ≈ 31%, reverb ≈ 7%, drive ≈ 1,4%. La IR è la voce
più cara, e i suoi `taps` sono un parametro del preset:

| `ir.taps` | durata coda | CPU |
|---|---|---|
| 2048 | 42,7 ms | 85,8% |
| 1024 | 21,3 ms | 70,8% |
| 512 | 10,7 ms | 61,8% |

Con 512 tap il carico scende sotto il 65% e su quella macchina gli xrun sono
passati a **zero** in tre minuti di prova. Per una cassa 512 tap (10,7 ms)
bastano: la coda oltre i ~10 ms è ambiente, non cono. Scendere è una scelta di
qualità, non un obbligo.

Nota: ingrandire il buffer **non** riduce questo costo — il lavoro è per
campione, non per blocco. Misurato: 64 frame 89,7%, 128 frame 86,1%,
256 frame 82,0%. Il buffer serve contro il jitter di scheduling, non contro una
CPU satura.

### Cosa vuol dire "latenza"

All'avvio il motore stampa due righe, che misurano cose diverse:

```
latenza elaborazione: 0 campioni (0.00 ms) — nessun ritardo aggiunto dalla catena
latenza totale: 4.00 ms (buffer ALSA 192 frame, 4.00 ms, + 0.00 ms di catena)
```

La **catena** non aggiunge ritardo: il convolutore per le IR è overlap-save e
riempie il primo blocco senza spostare il segnale (`test/convolver_latency_test.cpp`
lo verifica a 64, 128 e 512 campioni). Gli slot che ritardano — delay, looper —
non contano come latenza, perché sono l'effetto voluto.

Il **ritardo percepito** è il buffer ALSA: è il tempo che passa tra quando il
campione entra e quando esce. A 48 kHz vale `buffer × periodi / 48000`; con
128×3 sono 8 ms, con 64×3 sono 4 ms.

Quindi uno "0" sulla catena non significa "nessun ritardo": guarda la seconda
riga.

### Tabella dei sintomi

| Sintomo | Prima cosa da controllare |
|---|---|
| xrun sporadici | `vcgencmd get_throttled`, alimentazione, hub USB |
| xrun continui | buffer troppo piccolo, priorità FIFO non attiva |
| max blocco > periodo | la CPU non sta nel tempo: buffer 128, catena più corta, capability realtime |
| xrun dopo un po' | swap/zram attivo e nessun `mlockall`: servono le capability (`cap_ipc_lock`) |
| click allo switch | rampa di bypass, ma anche zeri nei buffer non inizializzati |
| audio distorto | clipping sul master (`--gain`), fondo scala XTONE |
| device non trovato | `aplay -l`, numero di scheda cambiato |
| MIDI assente | `amidi -l`, `aconnect -l`, cavo OTG |

### Dopo ogni modifica: due script

Le operazioni sono divise in due, così la build non richiede mai sudo:

```bash
./scripts/build.sh        # compila e testa, nessun sudo
./scripts/install.sh      # capability, governor, servizi (chiede la password)
```

Oppure, senza compilare sul Pi (più veloce e senza OOM da LTO):

```bash
./scripts/cross-build.sh  # sul Mac, container aarch64 -> build-arm64/namzero-lite
./scripts/deploy.sh       # copia il binario sul Pi e applica setcap
```

`build.sh`:

1. si rifiuta di compilare se il motore è in esecuzione (`ETXTBSY` e contesa CPU);
2. compila con **un job** (`-j2` fa uccidere `cc1plus` dall'OOM);
3. lancia i test;
4. ricorda di eseguire `install.sh` (dopo la build le capability del file sono perse).

`install.sh` (idempotente):

1. riapplica `cap_sys_nice,cap_ipc_lock` per l'uso **manuale**;
2. mette il governor su `performance` e lo rende persistente (unit `cpu-performance`);
3. prepara il venv e le dipendenze del bridge (`dbus-fast`);
4. installa e abilita le unit **`namzero-lite`** e **`namzero-ble-bridge`**, e le avvia;
5. verifica capability, governor, stato dei due servizi e log del motore.

Le capability del file **sopravvivono ai riavvii** ma non alle ricompilazioni; il
servizio non ne ha bisogno perché la unit usa `AmbientCapabilities`. Dopo una
build rilancia `install.sh` solo se vuoi usare il motore a mano (senza servizio).

Se gli xrun restano, in ordine di efficacia:

1. `sudo setcap cap_sys_nice,cap_ipc_lock+ep build/namzero-lite` (RT + memoria
   bloccata: toglie sia la prelazione sia i page fault dello swap);
2. `"period_frames": 128` nel preset (budget 2.67 ms invece di 1.33, +1.33 ms di
   latenza);
3. governor `performance`:
   `sudo sh -c 'echo performance > /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor'`;
4. meno roba accesa: riverbero/delay fuori, IR con meno tap;
5. processi pesanti accanto al motore: il bridge BLE (Bun) costa ~9% di CPU e
   ~60 MB, che su 415 MB con zram si sentono.
