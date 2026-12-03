#!/usr/bin/env bash
# Crea o verifica il venv Python che serve al front-end macOS.
#
# Perche' un venv e non il python di sistema: il front-end usa PyObjC
# (WKWebView, NSApplication), che su macOS non e' nel Python preinstallato. Il
# venv sta nella home dell'utente e non dentro il bundle, perche' un venv
# contiene percorsi assoluti e si romperebbe appena il .app viene spostato.
#
# Uso:
#   ./scripts/macos-venv.sh check     # esce 0 se il venv e' pronto
#   ./scripts/macos-venv.sh create    # lo crea o lo ripara
set -euo pipefail

VENV="${NAMZERO_VENV:-$HOME/Library/Application Support/namzero-lite/venv}"
ACTION="${1:-check}"

# Un interprete che possa creare venv. /usr/bin/python3 e' quello dei Command
# Line Tools: va bene per il web server (solo stdlib) ma e' vecchio e senza
# PyObjC, quindi qui si cercano prima quelli "veri".
find_python() {
  for cand in /usr/local/bin/python3.13 /usr/local/bin/python3.12 \
              /opt/homebrew/bin/python3.13 /opt/homebrew/bin/python3.12 \
              /opt/homebrew/bin/python3 /usr/local/bin/python3 /usr/bin/python3; do
    if [ -x "$cand" ] && "$cand" -c 'import sys; sys.exit(0 if sys.version_info >= (3, 9) else 1)' 2>/dev/null; then
      printf '%s' "$cand"
      return 0
    fi
  done
  return 1
}

venv_ok() {
  [ -x "$VENV/bin/python3" ] || return 1
  "$VENV/bin/python3" - <<'PY' 2>/dev/null
import objc
from AppKit import NSApplication
from WebKit import WKWebView
PY
}

case "$ACTION" in
  check)
    venv_ok && exit 0
    echo "venv non pronto: $VENV" >&2
    exit 1
    ;;
  create)
    if venv_ok; then
      echo "venv gia' pronto: $VENV"
      exit 0
    fi
    PY="$(find_python)" || { echo "nessun python3 >= 3.9 trovato" >&2; exit 1; }
    echo "   interprete: $PY ($("$PY" -c 'import platform;print(platform.python_version())'))"
    mkdir -p "$(dirname "$VENV")"
    if [ ! -x "$VENV/bin/python3" ]; then
      rm -rf "$VENV"
      "$PY" -m venv "$VENV"
    fi
    echo "   aggiorno pip"
    "$VENV/bin/python3" -m pip install --quiet --upgrade pip
    echo "   installo PyObjC (Cocoa + WebKit, ~30 MB)"
    "$VENV/bin/python3" -m pip install --quiet \
      pyobjc-framework-Cocoa pyobjc-framework-WebKit
    if venv_ok; then
      echo "venv pronto: $VENV"
    else
      echo "PyObjC installato ma non importabile: guarda l'errore sopra" >&2
      exit 1
    fi
    ;;
  *)
    echo "uso: $0 {check|create}" >&2
    exit 2
    ;;
esac
