#!/usr/bin/env bash
# Costruisce il pacchetto portabile Windows (zip autoconsistente, niente
# installazione) a partire dal motore gia' compilato per Windows.
#
# Contenuto:
#   namzero-lite.exe     motore (build-win/, mingw o MSVC)
#   web/                 UI
#   config/              config di fabbrica adattata a Windows
#   models/  irs/        modelli e IR di fabbrica
#   python/              Python embeddable (solo stdlib: serve a web/server.py)
#   namzero-lite.bat     avvio: motore + server + browser
#
# Uso:
#   ./scripts/build-win-zip.sh                 # zip completo (modelli + IR)
#   ./scripts/build-win-zip.sh --light         # senza modelli/IR (~5 MB)
#   ./scripts/build-win-zip.sh --no-zip        # solo la cartella in dist/
#   ENGINE=percorso/namzero-lite.exe ./scripts/build-win-zip.sh
#
# Perche' non c'e' un installer: Inno Setup gira solo su Windows e PyInstaller
# non fa cross-compilazione, quindi la finestra WebView2 non si puo' produrre
# qui. Questo pacchetto invece si costruisce interamente da macOS: il motore
# c'e' gia', il web server e' stdlib pura e Python embeddable e' un archivio
# ufficiale di python.org. Parte col browser di sistema.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO"

VERSION="$(cat VERSION 2>/dev/null || echo 0.0.0)"
PY_VER="${PY_VER:-3.11.9}"
PY_URL="https://www.python.org/ftp/python/${PY_VER}/python-${PY_VER}-embed-amd64.zip"
ENGINE="${ENGINE:-build-win/namzero-lite.exe}"
LIGHT=0
MAKE_ZIP=1
for arg in "$@"; do
  case "$arg" in
    --light) LIGHT=1 ;;
    --no-zip) MAKE_ZIP=0 ;;
    -h|--help) sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "opzione sconosciuta: $arg" >&2; exit 2 ;;
  esac
done

NAME="namzero-lite-${VERSION}-win64-portable"
STAGE="dist/$NAME"
CACHE="build-win/cache"
PYZIP="$CACHE/python-${PY_VER}-embed-amd64.zip"

if [ ! -f "$ENGINE" ]; then
  cat >&2 <<EOF
motore Windows mancante: $ENGINE
  compilalo prima:  ./scripts/build-win.sh
  oppure indicane uno:  ENGINE=percorso/namzero-lite.exe $0
EOF
  exit 1
fi
case "$(file -b "$ENGINE")" in
  *PE32*x86-64*) ;;
  *) echo "attenzione: $ENGINE non sembra un eseguibile Windows x64" >&2 ;;
esac

echo "== staging $STAGE"
rm -rf "$STAGE"
mkdir -p "$STAGE" "$CACHE"

cp "$ENGINE" "$STAGE/namzero-lite.exe"

# web: solo gli asset serviti, niente __pycache__
mkdir -p "$STAGE/web"
rsync -a --exclude '__pycache__' --exclude '*.pyc' web/ "$STAGE/web/"

# config: copia fedele, poi adattamento a Windows
mkdir -p "$STAGE/config"
cp -R config/presets "$STAGE/config/presets"
for f in midi.json tone3000.json wifi.json config.example.json; do
  [ -f "config/$f" ] && cp "config/$f" "$STAGE/config/$f"
done
cp config/presets.json "$STAGE/config/presets.json"

# Il preset di fabbrica nasce sul Raspberry, dove il device e' "hw:XTONE".
# Su Windows quel nome non esiste (endpoint WASAPI) e ogni avvio stamperebbe
# un errore prima del fallback. "default" e' l'endpoint predefinito di sistema.
python3 - "$STAGE/config/presets.json" <<'PY'
import json, sys
path = sys.argv[1]
with open(path, encoding="utf-8") as f:
    doc = json.load(f)
doc.setdefault("audio", {})
doc["audio"]["device"] = "default"
with open(path, "w", encoding="utf-8") as f:
    json.dump(doc, f, indent=2, ensure_ascii=False)
    f.write("\n")
PY

# midi.json: i nomi dei device sono ALSA ("hw:V106"). Su Windows si usano i
# nomi WinMM, che non si possono indovinare: il device vuoto fa scegliere al
# motore il primo ingresso disponibile, che per una chiavetta con un solo
# pedale e' la scelta giusta. Il resto della mappa (CC, LED) resta com'e'.
python3 - "$STAGE/config/midi.json" <<'PY'
import json, os, sys
path = sys.argv[1]
if os.path.exists(path):
    with open(path, encoding="utf-8") as f:
        doc = json.load(f)
    doc["device"] = ""
    doc.setdefault("ble", {})["socket"] = ""
    with open(path, "w", encoding="utf-8") as f:
        json.dump(doc, f, indent=2, ensure_ascii=False)
        f.write("\n")
PY

# modelli e IR di fabbrica (i .nam e i .wav sono in git ma il pacchetto li
# copia comunque: senza, i preset di fabbrica non suonano)
if [ "$LIGHT" = 1 ]; then
  echo "   --light: niente models/ e irs/"
  mkdir -p "$STAGE/models" "$STAGE/irs"
  : > "$STAGE/models/.keep"
  : > "$STAGE/irs/.keep"
else
  mkdir -p "$STAGE/models" "$STAGE/irs"
  cp models/*.nam "$STAGE/models/" 2>/dev/null || true
  cp irs/*.wav "$STAGE/irs/" 2>/dev/null || true
fi

cp VERSION "$STAGE/VERSION"

# Python embeddable: la sola cosa che il motore non puo' fare da solo
# (web/server.py e' l'unico pezzo in Python). Scaricato una volta in cache.
if [ ! -f "$PYZIP" ]; then
  echo "== scarico Python ${PY_VER} embeddable"
  curl -fL --retry 2 -o "$PYZIP.tmp" "$PY_URL"
  mv "$PYZIP.tmp" "$PYZIP"
fi
mkdir -p "$STAGE/python"
( cd "$STAGE/python" && unzip -q -o "$REPO/$PYZIP" )
# Nel pacchetto embeddable l'isolated mode e' attivo e sys.path viene dal
# ._pth: senza questa riga `import` troverebbe solo lo zip della stdlib.
PY_PTH="$STAGE/python/python311._pth"
if [ -f "$PY_PTH" ]; then
  grep -qx '\.' "$PY_PTH" || printf '.\n' >> "$PY_PTH"
fi

cat > "$STAGE/namzero-lite.bat" <<'BAT'
@echo off
rem namzero-lite portabile: motore + UI nel browser, tutto dentro questa cartella.
setlocal
cd /d "%~dp0"
"%~dp0python\python.exe" "%~dp0namzero-lite-portable.py" %*
if errorlevel 1 (
  echo.
  echo Avvio non riuscito. Il log e' namzero-lite.log in questa cartella.
  pause
)
BAT
# cmd.exe vuole CRLF per i .bat
python3 - "$STAGE/namzero-lite.bat" <<'PY'
import sys
p = sys.argv[1]
data = open(p, "rb").read().replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
open(p, "wb").write(data)
PY

cp packaging/windows/namzero-lite-portable.py "$STAGE/namzero-lite-portable.py"

# Guida alla latenza: e' il primo posto dove guarda chi ha il ritardo alto, e
# dentro lo zip la trova senza andare sul repository.
if [ -f docs/focusrite-windows.md ]; then
  cp docs/focusrite-windows.md "$STAGE/LATENZA-WINDOWS.md"
fi

cat > "$STAGE/LEGGIMI.txt" <<'TXT'
namzero-lite - pacchetto portabile (Windows x64)
================================================

Avvio
-----
Doppio clic su namzero-lite.bat. Si apre il browser su
http://127.0.0.1:8080 (se la porta e' occupata ne usa un'altra: il numero
esatto viene stampato nella finestra e scritto in namzero-lite.log).

La finestra nera e' il launcher: chiudendola si fermano motore e web server.
Se Windows mostra "Windows ha protetto il PC", e' SmartScreen su un eseguibile
nuovo e non firmato: "Ulteriori informazioni" -> "Esegui comunque".

Niente installazione
--------------------
Tutto sta in questa cartella: config, preset, modelli, IR, log. Si puo'
copiare su una chiavetta o in un'altra cartella e riparte con quello che c'e'
dentro. Non si scrive niente in %APPDATA%, %LOCALAPPDATA% o nel registro.

Audio
-----
La config di fabbrica usa il device predefinito di Windows
(config/presets.json -> audio.device = "default"): in Impostazioni >
Interfaccia audio scegli la tua interfaccia (XTONE compresa) dall'elenco.
Il motore apre WASAPI in modalita' condivisa: il periodo (la dimensione dei
blocchi) lo decide il driver, non l'applicazione. Non e' un valore fisso: sulla
stessa macchina puo' essere 10 ms come 22 ms, e da li' viene quasi tutta la
latenza. Nel log cerca la riga:

    audio: <device> | 48000 Hz | periodo N frame | ...

e la riga "latenza totale", che ora dice periodo + priming + catena.

Se il ritardo si sente: LATENZA-WINDOWS.md, in questa stessa cartella.

MIDI
----
La mappa e' quella di config/midi.json, ma il device e' vuoto: il motore
prende il primo ingresso MIDI disponibile. Se hai piu' pedali, scrivi il nome
WinMM esatto (Impostazioni > MIDI mostra l'elenco).

BLE MIDI (Chocolate) non e' supportato su Windows: e' fuori perimetro.

Problemi
--------
namzero-lite.log nella stessa cartella contiene stdout/stderr di motore e web
server. Se non si sente nulla, il motivo e' quasi sempre il device audio: il
motore resta in piedi anche senza audio, e la UI lo dice in alto.

Se la UI dice "motore non raggiungibile" o "manca il file-porta", il motore
non e' partito (guarda il log) oppure e' di un altro utente: il canale di
controllo passa da un file in %TEMP%, che cambia a ogni avvio. Su Windows 10
1803+ o 11 non serve nessun prerequisito aggiuntivo: dalla 0.2.3 il canale e'
TCP su 127.0.0.1 e non usa piu' AF_UNIX (che il Python per Windows non espone).

Contenuto
---------
LATENZA-WINDOWS.md        come abbassare la latenza su Windows
namzero-lite.exe          motore
web\                      interfaccia
config\                   preset e mappa MIDI
models\  irs\             modelli NAM e IR di fabbrica
python\                   Python embeddable (serve al web server)
TXT

echo "== contenuto"
du -sh "$STAGE" | sed 's/^/   /'
ls -1 "$STAGE" | sed 's/^/   /'

if [ "$MAKE_ZIP" = 1 ]; then
  OUTFILE="dist/$NAME.zip"
  rm -f "$OUTFILE"
  echo "== zip $OUTFILE"
  ( cd dist && zip -q -r -9 "$NAME.zip" "$NAME" )
  ls -lh "$OUTFILE" | awk '{print "   " $5, $9}'
  echo "   sha256: $(shasum -a 256 "$OUTFILE" | cut -d' ' -f1)"
fi
