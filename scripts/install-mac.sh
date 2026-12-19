#!/usr/bin/env bash
# Installa namzero-lite.app su macOS e prepara l'ambiente Python.
#
# Non usa sudo e non tocca /Applications se non e' scrivibile: in quel caso
# mette il bundle in ~/Applications. Nessun file di sistema viene modificato,
# quindi disinstallare vuol dire trascinare il .app nel cestino e cancellare
# ~/Library/Application Support/namzero-lite.
#
# Uso:
#   ./scripts/install-mac.sh              # usa dist/namzero-lite.app
#   ./scripts/install-mac.sh --build      # costruisce prima
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO"

[ "$(uname -s)" = "Darwin" ] || { echo "questo script e' per macOS" >&2; exit 1; }

if [ "${1:-}" = "--build" ]; then
  ./scripts/build-mac.sh
fi

APP="dist/namzero-lite.app"
[ -d "$APP" ] || { echo "manca $APP: lancia prima ./scripts/build-mac.sh" >&2; exit 1; }

# ── destinazione ──────────────────────────────────────────────────────────
DEST=""
if [ -w /Applications ]; then
  DEST="/Applications"
else
  DEST="$HOME/Applications"
  mkdir -p "$DEST"
  echo "   /Applications non e' scrivibile: installo in $DEST"
fi

echo "== copio il bundle in $DEST"
rm -rf "$DEST/namzero-lite.app"
cp -R "$APP" "$DEST/namzero-lite.app"

# La copia invalida la firma ad-hoc fatta nel repo: si rifirma sul posto,
# altrimenti macOS rifiuta di avviare il binario dopo la copia.
if command -v codesign >/dev/null 2>&1; then
  codesign --force --deep --sign - "$DEST/namzero-lite.app" >/dev/null 2>&1 \
    && echo "   firmato ad-hoc" \
    || echo "   ATTENZIONE: firma ad-hoc non riuscita"
fi

# ── ambiente Python ───────────────────────────────────────────────────────
echo "== preparo l'ambiente Python (PyObjC)"
./scripts/macos-venv.sh create

# ── plugin AU/VST3 ────────────────────────────────────────────────────────
install_plugin() {
  local src="$1" dir="$2" name="$3" label="$4"
  if [ ! -d "$src" ]; then
    echo "   ATTENZIONE: $label assente ($src), salto: lancia prima ./scripts/build-mac.sh"
    return 0
  fi
  mkdir -p "$dir"
  rm -rf "$dir/$name"
  cp -R "$src" "$dir/$name"
  if command -v codesign >/dev/null 2>&1; then
    codesign --force --deep --sign - "$dir/$name" >/dev/null 2>&1 || true
  fi
  echo "   $label: $dir/$name"
}
echo "== installo i plugin"
install_plugin "dist/namzero-lite.component" \
  "$HOME/Library/Audio/Plug-Ins/Components" "namzero-lite.component" "AU"
install_plugin "dist/namzero-lite.vst3" \
  "$HOME/Library/Audio/Plug-Ins/VST3" "namzero-lite.vst3" "VST3"

if command -v auval >/dev/null 2>&1 && [ -d "$HOME/Library/Audio/Plug-Ins/Components/namzero-lite.component" ]; then
  if auval -v aufx Nzr0 Nmzr 2>/dev/null | grep -q "AU VALIDATION SUCCEEDED"; then
    echo "   auval: PASS (il plugin AU e' valido per i DAW)"
  else
    echo "   ATTENZIONE: auval non ha validato l'AU (riavvia GarageBand o controlla il log)"
  fi
fi

echo
echo "installato: $DEST/namzero-lite.app"
echo "avvia con:  open \"$DEST/namzero-lite.app\""
echo "plugin:     ~/Library/Audio/Plug-Ins/Components/namzero-lite.component"
echo "            ~/Library/Audio/Plug-Ins/VST3/namzero-lite.vst3"
echo
echo "Al primo avvio macOS puo' chiedere di confermare l'apertura di un'app"
echo "non firmata da uno sviluppatore: click destro sull'app -> Apri."
echo "In GarageBand: riavvia l'app, poi traccia -> plugin -> Audio Units ->"
echo "Effect -> namzero -> namzero-lite. La finestra del plugin mostra la GUI."
echo
echo "config per-utente: ~/.config/namzero"
echo "dati (modelli, IR): ~/.local/share/namzero"
echo "log del launcher:  ~/.local/state/namzero/namzero-lite-gui.log"
echo "log del server interno del plugin (in GarageBand):"
echo "  ~/Library/Containers/com.apple.garageband10/Data/.local/share/namzero/state/plugin-server.log"
