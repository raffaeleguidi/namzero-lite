#!/usr/bin/env bash
# Costruisce namzero-lite.app per macOS: motore, web UI, preset, modelli, IR.
#
# Non compila per altre piattaforme e non tocca il pacchetto .deb: e' il
# corrispettivo di scripts/build-deb.sh per il Mac.
#
# Uso:
#   ./scripts/build-mac.sh              # build + test + bundle
#   ./scripts/build-mac.sh --no-test    # salta ctest
#
# Il venv con PyObjC NON viene creato qui: un venv contiene percorsi assoluti
# e non sopravvive al trasferimento del bundle. Lo crea scripts/install-mac.sh
# (o il primo avvio) nella home dell'utente.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO"

RUN_TESTS=1
PYTHON_RUNTIME="${NAMZERO_PYTHON_RUNTIME:-}"
while [ $# -gt 0 ]; do
  case "$1" in
    --no-test) RUN_TESTS=0; shift ;;
    --python-runtime)
      [ $# -ge 2 ] || { echo "serve il percorso dopo --python-runtime" >&2; exit 2; }
      PYTHON_RUNTIME="$2"; shift 2 ;;
    --python-runtime=*) PYTHON_RUNTIME="${1#*=}"; shift ;;
    -h|--help) sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "opzione sconosciuta: $1" >&2; exit 2 ;;
  esac
done

# Runtime Python portabile per il server interno del plugin (indispensabile in
# sandbox GarageBand: /usr/bin/python3 e' uno stub xcrun vietato). Se non e'
# indicato, si cerca un python-build-standalone di uv nella home.
if [ -z "$PYTHON_RUNTIME" ]; then
  for cand in "$HOME"/.local/share/uv/python/cpython-*/; do
    [ -x "${cand}bin/python3" ] && PYTHON_RUNTIME="${cand%/}"
  done
fi
if [ -n "$PYTHON_RUNTIME" ] && [ ! -x "$PYTHON_RUNTIME/bin/python3" ]; then
  echo "errore: PYTHON_RUNTIME non valido (manca bin/python3): $PYTHON_RUNTIME" >&2
  exit 1
fi

[ "$(uname -s)" = "Darwin" ] || { echo "questo script e' per macOS" >&2; exit 1; }

VERSION="$(cat VERSION 2>/dev/null || echo 0.0.0)"
APP="dist/namzero-lite.app"
CONTENTS="$APP/Contents"
RES="$CONTENTS/Resources"
APPDIR="$RES/app"

echo "== namzero-lite $VERSION per macOS ($(uname -m))"

# ── core NAM ──────────────────────────────────────────────────────────────
# Il core non e' nel repo (50 MB, licenza a parte). Si cerca in .nam/ come fa
# build-deb.sh; senza, lo slot amp non esiste e il resto funziona lo stesso.
NAM_ARG=()
if [ -d .nam ]; then
  NAM_ARG=(-DNAM_DIR="$REPO/.nam")
  echo "   core NAM: $REPO/.nam"
else
  echo "   ATTENZIONE: .nam assente, build SENZA slot amp"
fi

# ── motore ────────────────────────────────────────────────────────────────
BUILD=build-mac
echo "== compilo ($BUILD)"
PY_ARG=()
if [ -n "$PYTHON_RUNTIME" ]; then
  PY_ARG=(-DNAMZERO_PYTHON_RUNTIME="$PYTHON_RUNTIME")
  echo "   runtime Python plugin: $PYTHON_RUNTIME"
else
  echo "   ATTENZIONE: nessun runtime Python per il plugin (usa --python-runtime);"
  echo "   il server interno del plugin userebbe python di sistema (in sandbox GB non va)"
fi
# Bash 3.2 (macOS) con `set -u` tratta come errore un array vuoto in
# "${arr[@]}": si aggiungono gli argomenti solo quando ci sono.
CMAKE_ARGS=(-S . -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release)
if [ "${#NAM_ARG[@]}" -gt 0 ]; then CMAKE_ARGS+=("${NAM_ARG[@]}"); fi
if [ "${#PY_ARG[@]}" -gt 0 ]; then CMAKE_ARGS+=("${PY_ARG[@]}"); fi
cmake "${CMAKE_ARGS[@]}" >/dev/null
cmake --build "$BUILD" -j "$(sysctl -n hw.ncpu)" | grep -Ev '^\[[0-9]+/[0-9]+\] (Building|Linking)' || true

if [ "$RUN_TESTS" = 1 ]; then
  echo "== test"
  # Su fallimento si mostra il log completo: il riassunto nelle ultime righe
  # non basta a capire quale controllo e' caduto (utile su CI).
  if ! ctest --test-dir "$BUILD" --output-on-failure > "$BUILD/ctest.log" 2>&1; then
    cat "$BUILD/ctest.log"
    exit 1
  fi
  tail -4 "$BUILD/ctest.log"
fi

# ── bundle ────────────────────────────────────────────────────────────────
echo "== controllo sintattico del JS delle pagine"
./scripts/check-web-js.sh

echo "== assemblo il bundle"
rm -rf "$APP"
mkdir -p "$APPDIR" "$CONTENTS/MacOS" "$RES"

install -m 0755 "$BUILD/namzero-lite" "$APPDIR/namzero-lite"

# web UI e launcher condiviso: gli stessi file del pacchetto Debian
cp -R web "$APPDIR/web"
install -m 0644 packaging/launcher/namzero-lite-gui.py "$APPDIR/namzero-lite-gui.py"
install -m 0644 packaging/macos/namzero-lite-mac.py "$APPDIR/namzero-lite-mac.py"
install -m 0644 packaging/macos/namzero-lite-wkdelegate.py "$APPDIR/namzero-lite-wkdelegate.py"

# Icona del bundle: si genera da assets/ con scripts/make-icons.py (l'ICNS e'
# gia' nel repo, la build non ha bisogno di Pillow ne' di iconutil).
if [ -f packaging/macos/namzero-lite.icns ]; then
  install -m 0644 packaging/macos/namzero-lite.icns "$RES/namzero-lite.icns"
else
  echo "ATTENZIONE: packaging/macos/namzero-lite.icns assente: icona generica" >&2
fi

# config, preset, modelli, IR: la factory che il launcher copia nella home
cp -R config "$APPDIR/config"
# Attenzione ai nomi: il launcher cerca i modelli in models/ e le IR di
# fabbrica in irs-factory/ (irs/ e' la directory dei dati per-utente, e nel
# pacchetto sta nella home). Metterle in irs/ qui vorrebbe dire non copiarle
# mai e ritrovarsi con lo slot IR spento al primo avvio.
mkdir -p "$APPDIR/models" "$APPDIR/irs-factory"
if compgen -G "models/*.nam" >/dev/null; then cp models/*.nam "$APPDIR/models/"; fi
if compgen -G "irs/*.wav" >/dev/null; then cp irs/*.wav "$APPDIR/irs-factory/"; fi
printf '%s\n' "$VERSION" > "$APPDIR/VERSION"

# Il preset di fabbrica arriva dal repo, dove il device e' "hw:XTONE" perche'
# il target e' il Pi. Su macOS quel nome non esiste: un primo avvio con
# "default" evita un tentativo fallito e una riga d'errore nel log. Chi ha
# gia' una config per-utente non viene toccato (il launcher non sovrascrive).
python3 - "$APPDIR/config/presets.json" <<'PYFIX'
import json, sys
path = sys.argv[1]
with open(path) as fh:
    cfg = json.load(fh)
audio = cfg.setdefault("audio", {})
audio["device"] = "default"
with open(path, "w") as fh:
    json.dump(cfg, fh, indent=2)
    fh.write("\n")
PYFIX

# Il motore apre config/ relativa alla cwd, e il launcher ci mette la root
# dati per-utente: qui serve solo che la factory esista nel bundle.

# ── eseguibile del bundle ─────────────────────────────────────────────────
cat > "$CONTENTS/MacOS/namzero-lite" <<'LAUNCH'
#!/bin/sh
# Avvia il front-end con l'interprete del venv (PyObjC non e' nel sistema).
set -eu
SELF="$0"
while [ -L "$SELF" ]; do SELF="$(readlink "$SELF")"; done
MACOS_DIR="$(cd "$(dirname "$SELF")" && pwd)"
APP_DIR="$(cd "$MACOS_DIR/../Resources/app" && pwd)"
VENV="${NAMZERO_VENV:-$HOME/Library/Application Support/namzero-lite/venv}"

if [ ! -x "$VENV/bin/python3" ]; then
  # Primo avvio senza installazione: si crea il venv. Puo' richiedere rete.
  osascript -e 'display notification "Preparo l'"'"'ambiente Python (una volta sola)..." with title "namzero-lite"' >/dev/null 2>&1 || true
  if ! NAMZERO_VENV="$VENV" "$APP_DIR/namzero-lite-venv.sh" create; then
    osascript -e 'display dialog "namzero-lite: non riesco a preparare l'"'"'ambiente Python.\nEsegui scripts/install-mac.sh dal repo." buttons {"OK"} default button 1 with icon caution' >/dev/null 2>&1 || true
    exit 1
  fi
fi

exec "$VENV/bin/python3" "$APP_DIR/namzero-lite-mac.py" "$@"
LAUNCH
chmod 0755 "$CONTENTS/MacOS/namzero-lite"

# script di creazione del venv, dentro il bundle (usato dal primo avvio)
install -m 0755 scripts/macos-venv.sh "$APPDIR/namzero-lite-venv.sh"

for f in "$APPDIR/namzero-lite-mac.py" "$APPDIR/namzero-lite-gui.py" \
         "$APPDIR/namzero-lite-wkdelegate.py" "$APPDIR/web/server.py"; do
  [ -f "$f" ] || { echo "manca $f nel bundle" >&2; exit 1; }
done

# ── Info.plist ────────────────────────────────────────────────────────────
cat > "$CONTENTS/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleName</key><string>namzero-lite</string>
  <key>CFBundleDisplayName</key><string>namzero-lite</string>
  <key>CFBundleIconFile</key><string>namzero-lite</string>
  <key>CFBundleIdentifier</key><string>net.namzero.lite</string>
  <key>CFBundleExecutable</key><string>namzero-lite</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>${VERSION}</string>
  <key>CFBundleVersion</key><string>${VERSION}</string>
  <key>LSMinimumSystemVersion</key><string>11.0</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>LSApplicationCategoryType</key><string>public.app-category.music</string>
  <key>NSMicrophoneUsageDescription</key>
  <string>namzero-lite legge la chitarra dall'interfaccia audio per elaborarla in tempo reale.</string>
  <key>CFBundleURLTypes</key>
  <array>
    <dict>
      <key>CFBundleURLName</key><string>net.namzero.lite</string>
      <key>CFBundleURLSchemes</key>
      <array><string>namzero</string></array>
    </dict>
  </array>
</dict>
</plist>
PLIST

# ── firma ad-hoc ──────────────────────────────────────────────────────────
# Non e' una firma di sviluppatore: serve solo a far accettare il bundle a
# macOS su una macchina che lo ha costruito. Per distribuirlo ad altri serve
# un certificato Apple (e la notarizzazione).
if command -v codesign >/dev/null 2>&1; then
  codesign --force --deep --sign - "$APP" >/dev/null 2>&1 \
    && echo "   firmato ad-hoc" \
    || echo "   ATTENZIONE: firma ad-hoc non riuscita (il bundle si apre lo stesso)"
fi

# ── plugin AU/VST3 (se JUCE e' presente) ──────────────────────────────────
if [ -d third_party/JUCE ]; then
  echo "== assemblo i bundle plugin"
  stage_plugin() {
    local src="$1" dst="$2" label="$3"
    [ -d "$src" ] || { echo "   ATTENZIONE: $label assente in $src"; return 0; }
    rm -rf "$dst"
    cp -R "$src" "$dst"
    # Le risorse del plugin: server web + runtime Python portabile.
    mkdir -p "$dst/Contents/Resources/server"
    rsync -a --delete --exclude '__pycache__' "$REPO/web/" "$dst/Contents/Resources/server/web/"
    if [ -n "$PYTHON_RUNTIME" ]; then
      rm -rf "$dst/Contents/Resources/python"
      mkdir -p "$dst/Contents/Resources/python"
      rsync -a "$PYTHON_RUNTIME/" "$dst/Contents/Resources/python/"
    fi
    if [ "$(basename "$src")" = "namzero-lite.vst3" ]; then
      # Lo struct contiene un bundle interno; la firma --deep lo copre.
      :
    fi
    if command -v codesign >/dev/null 2>&1; then
      codesign --force --deep --sign - "$dst" >/dev/null 2>&1 || true
    fi
    echo "   $label: $dst ($(du -sh "$dst" | cut -f1))"
  }
  AU_SRC="$BUILD/namzero_plugin_artefacts/Release/AU/namzero-lite.component"
  VST3_SRC="$BUILD/namzero_plugin_artefacts/Release/VST3/namzero-lite.vst3"
  stage_plugin "$AU_SRC" "dist/namzero-lite.component" "AU"
  stage_plugin "$VST3_SRC" "dist/namzero-lite.vst3" "VST3"
else
  echo "   third_party/JUCE assente: salto i bundle plugin (solo app desktop)"
fi

echo
echo "pronto: $REPO/$APP"
echo "   contenuto: $(du -sh "$APPDIR" | cut -f1) in $APPDIR"
echo "   plugin:   dist/namzero-lite.component, dist/namzero-lite.vst3"
echo "   installa con: ./scripts/install-mac.sh"
echo "   pacchetto:    ./scripts/package-mac.sh"
