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

echo
echo "installato: $DEST/namzero-lite.app"
echo "avvia con:  open \"$DEST/namzero-lite.app\""
echo
echo "Al primo avvio macOS puo' chiedere di confermare l'apertura di un'app"
echo "non firmata da uno sviluppatore: click destro sull'app -> Apri."
echo
echo "config per-utente: ~/.config/namzero"
echo "dati (modelli, IR): ~/.local/share/namzero"
echo "log del launcher:  ~/.local/state/namzero/namzero-lite-gui.log"
