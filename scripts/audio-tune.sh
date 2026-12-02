#!/usr/bin/env bash
# Diagnostica e messa a punto dell'audio realtime su Raspberry Pi.
#
# Nasce da un caso concreto: su una Pi 3 B con XTONE si sentivano click. I log
# dicevano la verita' ma andavano letti insieme: xrun sporadici + under-voltage
# nel throttling + discovery BLE ogni 12 s. Nessuna di queste cose da sola
# spiega il sintomo, e cercarle a mano richiede cinque comandi diversi.
#
#   ./scripts/audio-tune.sh            # solo diagnosi (non tocca nulla)
#   ./scripts/audio-tune.sh check      # idem
#   ./scripts/audio-tune.sh apply      # riduce le interferenze (usa sudo)
#   ./scripts/audio-tune.sh revert     # annulla quello che ha fatto apply
#
# "apply" NON tocca l'alimentazione, che e' la causa piu' comune degli xrun su
# Pi: quella si risolve con un alimentatore adeguato (5V/2.5A sulla Pi 3).
# Lo script lo ricorda nel referto invece di fingere di averlo risolto.
set -euo pipefail
cd "$(dirname "$0")/.."

PORT="${NAMZERO_WEB_PORT:-8080}"
ASSUME_YES=0
MODE="check"

# Timer che fanno I/O pesante e possono rubare la CPU al thread audio. Su un
# apparecchio dedicato non servono mentre si suona; si riattivano con revert.
TIMERS=(
  apt-daily.timer
  apt-daily-upgrade.timer
  logrotate.timer
  rpi-zram-writeback.timer
  man-db.timer
)

say() { printf '\n== %s\n' "$*"; }
note() { printf '   %s\n' "$*"; }

usage() {
  sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}

while [ $# -gt 0 ]; do
  case "$1" in
  check | apply | revert) MODE="$1" ;;
  -y | --yes) ASSUME_YES=1 ;;
  -h | --help) usage 0 ;;
  *) echo "opzione sconosciuta: $1" >&2; usage 2 ;;
  esac
  shift
done

# ── utilita' ───────────────────────────────────────────────────────────────

# vcgencmd esiste solo sulla Raspberry Pi: su un laptop lo script funziona
# lo stesso, ma salta le sezioni che non hanno senso.
have_vc() { command -v vcgencmd >/dev/null 2>&1; }

# Legge un campo dal JSON di stato del motore, o stringa vuota se il motore non
# risponde. Preferisce python3 (c'e' sempre, lo usa la web UI) e ricade su
# grep: lo script deve funzionare anche su un sistema minimo.
engine_get() {
  local path="$1"
  python3 - "$PORT" "$path" <<'PY' 2>/dev/null || true
import json, sys, urllib.request
port, key = sys.argv[1], sys.argv[2]
try:
    with urllib.request.urlopen("http://127.0.0.1:%s/api/state" % port, timeout=3) as r:
        d = json.load(r)
except Exception:
    sys.exit(0)
cur = d
for part in key.split("."):
    if isinstance(cur, dict) and part in cur:
        cur = cur[part]
    else:
        sys.exit(0)
print(cur if cur is not None else "")
PY
}

# ── diagnosi ───────────────────────────────────────────────────────────────

report_throttling() {
  say "Alimentazione e throttling"
  if ! have_vc; then
    note "vcgencmd assente: non sembra una Raspberry Pi, salto"
    return 0
  fi
  local raw
  raw="$(vcgencmd get_throttled 2>/dev/null | cut -d= -f2 || echo "")"
  if [ -z "$raw" ]; then
    note "vcgencmd non risponde"
    return 0
  fi
  note "get_throttled = $raw"
  local warn=0
  # I bit bassi indicano una condizione ATTIVA ora, gli alti una avvenuta.
  # La distinzione conta: un undervoltage passato e' storia, uno attivo e' la
  # causa degli xrun che si stanno sentendo.
  local v=$((raw))
  (( v & 0x1 )) && { note "ATTIVO  under-voltage: la tensione cala ADESSO"; warn=1; }
  (( v & 0x2 )) && { note "ATTIVO  frequenza ARM limitata (calo di tensione)"; warn=1; }
  (( v & 0x4 )) && { note "ATTIVO  throttling in corso"; warn=1; }
  (( v & 0x8 )) && { note "ATTIVO  limite termico soft"; warn=1; }
  (( v & 0x10000 )) && note "passato under-voltage (e' successo)"
  (( v & 0x40000 )) && note "passato throttling (e' successo)"
  if [ "$v" -eq 0 ]; then
    note "nessun evento: alimentazione a posto"
  elif [ "$warn" = 1 ]; then
    note ""
    note ">>> Un calo di tensione abbassa la frequenza e rallenta TUTTO:"
    note "    il buffer piu' grande non compensa, perche' non e' un problema"
    note "    di tempo per blocco ma di clock che scende."
    note "    Pi 3: alimentatore 5V/2.5A. Poi ricontrolla: deve tornare 0x0."
  fi
  note "temperatura: $(vcgencmd measure_temp 2>/dev/null || echo '?')"
  note "governor:    $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null || echo '?')"
  note "frequenza:   $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq 2>/dev/null || echo '?') kHz"
}

report_engine() {
  say "Motore e interfaccia audio"
  local open buf periods dev
  open="$(engine_get audio.open)"
  if [ -z "$open" ]; then
    note "motore non raggiungibile su :$PORT (e' avviato? systemctl status namzero-lite)"
    return 0
  fi
  buf="$(engine_get audio.buffer)"
  periods="$(engine_get audio.periods)"
  dev="$(engine_get audio.device)"
  note "device: $dev | open: $open | buffer: $buf x $periods"
  if [ "$open" = "True" ] && [ -n "$buf" ] && [ "$buf" -gt 0 ] 2>/dev/null; then
    # La latenza che conta e' il buffer totale, non il periodo: e' quanto
    # tempo c'e' per riempire il blocco prima che l'hardware lo consumi.
    local total_ms
    total_ms="$(awk -v b="$buf" -v p="$periods" 'BEGIN{printf "%.2f", b*p*1000/48000}')"
    note "latenza buffer: ${total_ms} ms (${buf} frame x ${periods} periodi @ 48 kHz)"
  fi

  local pid
  pid="$(pgrep -x namzero-lite | head -1 || true)"
  if [ -n "$pid" ]; then
    note "thread audio: $(ps -L -p "$pid" -o cls=,rtprio= 2>/dev/null | head -1 | tr -s ' ')"
    note "memoria bloccata: $(awk '/VmLck/{print $2" kB"}' /proc/"$pid"/status 2>/dev/null)"
  fi
}

report_xruns() {
  say "xrun e picchi di elaborazione"
  if ! command -v journalctl >/dev/null 2>&1; then
    note "journalctl assente, salto"
    return 0
  fi
  # Le righe "attenzione: +N xrun" arrivano ogni ~5 s solo quando c'e' qualcosa
  # da segnalare: la somma dei +N e' il numero reale di xrun, non il numero di
  # righe (quelle con +0 sono solo picchi sopra soglia, senza xrun).
  local since="24 hours ago"
  local total peaks
  total="$(journalctl -u namzero-lite --no-pager --since "$since" 2>/dev/null |
    grep -oE '\+[0-9]+ xrun' | awk -F'+' '{s+=$2} END{print s+0}')"
  # I "max blocco" sono il picco per intervallo di monitoraggio: la mediana dice
  # quanto e' tipico, il massimo quanto e' brutto il caso peggiore. Il periodo
  # di riferimento lo stampa la sezione precedente (buffer x periodi).
  peaks="$(journalctl -u namzero-lite --no-pager --since "$since" 2>/dev/null |
    grep -oE 'max blocco [0-9.]+ ms' | awk '{print $3}' | sort -n |
    awk '{v[NR]=$1} END{if(NR) printf "%d campioni, mediana %.2f ms, massimo %.2f ms", NR, v[int(NR/2)+1], v[NR]; else printf "nessun campione"}')"
  note "finestra: ultime 24 ore"
  note "xrun:     $total"
  note "picchi:   $peaks"
  if [ "$total" -gt 0 ] 2>/dev/null; then
    note ""
    note ">>> Con xrun ricorrenti, in ordine di probabilita':"
    note "    1. alimentazione (vedi sopra: get_throttled deve essere 0x0)"
    note "    2. buffer troppo piccolo per questa CPU: alzalo da Impostazioni"
    note "    3. lavoro di sistema (apt, logrotate, BLE): ./scripts/audio-tune.sh apply"
  fi
}

report_ble() {
  say "Bridge BLE"
  local active
  active="$(systemctl is-active namzero-ble-bridge 2>/dev/null || true)"
  if [ "$active" != "active" ]; then
    note "non attivo (nessun rumore radio da questo lato)"
    return 0
  fi
  local n
  n="$(journalctl -u namzero-ble-bridge --no-pager --since "1 hour ago" 2>/dev/null |
    grep -cE 'nessun dispositivo BLE' || true)"
  note "attivo, discovery fallite nell'ultima ora: ${n:-0}"
  if [ "${n:-0}" -gt 5 ] 2>/dev/null; then
    note ""
    note ">>> Il pedale BLE non viene trovato ma il bridge continua a scandire."
    note "    Su Pi 3 WiFi e Bluetooth condividono lo stesso chip: una scansione"
    note "    continua mentre l'audio passa via WiFi crea picchi reali."
    note "    Se il pedale non lo usi:  sudo systemctl disable --now namzero-ble-bridge"
  fi
}

report_timers() {
  say "Manutenzione automatica"
  local u masked=0
  for u in "${TIMERS[@]}"; do
    local en
    en="$(systemctl is-enabled "$u" 2>/dev/null || true)"
    if [ "$en" = "masked" ]; then
      masked=$((masked + 1))
    else
      note "$u: ${en:-non presente}"
    fi
  done
  if [ "$masked" -gt 0 ]; then
    note "($masked gia' disattivati con 'apply')"
  else
    note ""
    note ">>> Questi timer fanno I/O pesante e girano anche mentre suoni."
    note "    Disattivali con: ./scripts/audio-tune.sh apply"
  fi
}

do_check() {
  report_throttling
  report_engine
  report_xruns
  report_ble
  report_timers
  say "Riepilogo"
  note "Nessuna modifica fatta: questa modalita' e' di sola lettura."
  note "Per ridurre le interferenze: ./scripts/audio-tune.sh apply"
}

# ── apply / revert ─────────────────────────────────────────────────────────

need_root() {
  if [ "$(id -u)" -eq 0 ]; then
    return 0
  fi
  if ! command -v sudo >/dev/null 2>&1; then
    echo "errore: serve root (o sudo) per modificare i servizi" >&2
    exit 1
  fi
  if ! sudo -n true 2>/dev/null; then
    echo "serve la password di sudo (verra' chiesta adesso)." >&2
  fi
  SUDO="sudo"
}

confirm() {
  local q="$1"
  if [ "$ASSUME_YES" = 1 ]; then
    return 0
  fi
  printf '%s [s/N] ' "$q"
  local a=""
  read -r a || a=""
  case "$a" in s | S | y | Y | si) return 0 ;; *) return 1 ;; esac
}

do_apply() {
  need_root
  say "Disattivo la manutenzione automatica"
  note "Su un apparecchio dedicato questi timer non servono mentre suoni."
  note "Si riattivano con: ./scripts/audio-tune.sh revert"
  if ! confirm "Procedo?"; then
    note "annullato"
    return 0
  fi
  local u
  for u in "${TIMERS[@]}"; do
    if systemctl list-unit-files "$u" >/dev/null 2>&1; then
      if $SUDO systemctl mask "$u" >/dev/null 2>&1; then
        note "disattivato: $u"
      else
        note "NON disattivato: $u (forse non esiste su questo sistema)"
      fi
    fi
  done

  say "Bridge BLE"
  if systemctl is-active namzero-ble-bridge >/dev/null 2>&1; then
    note "Il bridge continua a cercare il pedale BLE. Se lo usi, lascialo attivo:"
    note "la discovery serve a trovarlo."
    if confirm "Disattivo il bridge BLE?"; then
      $SUDO systemctl disable --now namzero-ble-bridge >/dev/null 2>&1 &&
        note "disattivato (si riattiva con: sudo systemctl enable --now namzero-ble-bridge)"
    else
      note "lasciato attivo"
    fi
  else
    note "non attivo, niente da fare"
  fi

  say "Fatto"
  note "L'alimentazione NON e' modificabile da qui: se get_throttled non e' 0x0"
  note "il problema e' hardware. Ricontrolla con: ./scripts/audio-tune.sh"
}

do_revert() {
  need_root
  say "Riattivo la manutenzione automatica"
  if ! confirm "Procedo?"; then
    note "annullato"
    return 0
  fi
  local u
  for u in "${TIMERS[@]}"; do
    if systemctl is-enabled "$u" 2>/dev/null | grep -q masked; then
      $SUDO systemctl unmask "$u" >/dev/null 2>&1 && note "riattivato: $u"
    fi
  done
  note ""
  note "Il bridge BLE non viene riattivato automaticamente: se l'avevi spento,"
  note "  sudo systemctl enable --now namzero-ble-bridge"
  note "I timer ripartono secondo il loro calendario, non subito."
}

case "$MODE" in
check) do_check ;;
apply) do_apply ;;
revert) do_revert ;;
esac
