#!/usr/bin/env bash
# Compila namzero-lite per Windows x64 e (se wine c'e') esegue i test C++ che
# non aprono un device audio. Gemello di scripts/build-mac.sh.
#
# Il percorso di distribuzione e' MSVC (.github/workflows/windows.yml); questo
# serve al ciclo veloce su una macchina non-Windows: mingw-w64 compila, wine64
# esegue. Quello che manca qui e' esattamente cio' che conta (audio vero, MIDI
# USB, LED), vedi WIN_PLAN.md §11.
#
# Uso:
#   ./scripts/build-win.sh                 # immagine docker + build + ctest in Wine
#   SKIP_WINE=1 ./scripts/build-win.sh     # solo build (niente ctest)
#   ./scripts/build-win.sh --no-nam        # senza slot amp (ciclo piu' corto)
#   ./scripts/build-win.sh --no-docker     # mingw/wine gia' installati sull'host
#   ./scripts/build-win.sh --in-container  # esegue dentro l'immagine (lo fa docker run)
#
# Variabili:
#   SKIP_WINE=1   salta ctest
#   NAM_DIR=...   checkout di NeuralAmpModelerCore (default: .nam se esiste)
#   IMAGE=...     nome dell'immagine (default: namzero-win-cross)
#   JOINTS=N      parallelismo della build (default: nproc)
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO"

IMAGE="${IMAGE:-namzero-win-cross}"
SKIP_WINE="${SKIP_WINE:-0}"
JOINTS="${JOINTS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"
IN_CONTAINER=0
USE_DOCKER=1
for arg in "$@"; do
  case "$arg" in
    --in-container) IN_CONTAINER=1 ;;
    --no-docker) USE_DOCKER=0 ;;
    --no-nam) NO_NAM=1 ;;
    -h|--help) sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "opzione sconosciuta: $arg" >&2; exit 2 ;;
  esac
done

VERSION="$(cat VERSION 2>/dev/null || echo 0.0.0)"
BUILD=build-win

# ── core NAM ──────────────────────────────────────────────────────────────
# Non e' nel repo (licenza a parte): se c'e' in .nam lo slot amp esiste,
# altrimenti il motore compila lo stesso (NAMZERO_HAVE_NAM non definito).
NAM_ARG=()
if [ "${NO_NAM:-0}" = 1 ]; then
  echo "   core NAM: escluso (--no-nam)"
elif [ -n "${NAM_DIR:-}" ]; then
  NAM_ARG=("-DNAM_DIR=$NAM_DIR")
  echo "   core NAM: $NAM_DIR"
elif [ -d .nam ]; then
  NAM_ARG=(-DNAM_DIR="$REPO/.nam")
  echo "   core NAM: $REPO/.nam"
else
  echo "   ATTENZIONE: .nam assente, build SENZA slot amp"
fi

# ── dentro l'immagine ─────────────────────────────────────────────────────
if [ "$IN_CONTAINER" = 1 ] || [ "$USE_DOCKER" = 0 ]; then
  if ! command -v x86_64-w64-mingw32-g++ >/dev/null 2>&1; then
    echo "x86_64-w64-mingw32-g++ non trovato: usa docker (senza --no-docker)" >&2
    exit 1
  fi

  echo "== namzero-lite $VERSION per Windows x64 (mingw-w64)"
  if [ "$SKIP_WINE" != 1 ]; then
    if command -v wine64 >/dev/null 2>&1; then
      WINE_EXE=wine64
    elif command -v wine >/dev/null 2>&1; then
      WINE_EXE=wine
    else
      echo "   wine assente: SKIP_WINE=1 implicito" >&2
      SKIP_WINE=1
    fi
  fi
  if [ "$SKIP_WINE" = 1 ]; then
    # Senza emulatore ctest non deve provare a eseguire gli .exe come binari
    # Linux: si toglie l'emulatore dal toolchain.
    EMULATOR_ARG=(-DCMAKE_CROSSCOMPILING_EMULATOR=)
  else
    # L'emulatore si passa SEMPRE, anche quando il toolchain lo troverebbe da
    # se': e' una variabile di cache, e una build fatta prima con SKIP_WINE=1
    # ci lascia dentro la stringa vuota. Poi ctest eseguiva gli .exe come
    # script di shell ("MZ...: not found") e falliva tutto senza dire perche'.
    EMULATOR_ARG=(-DCMAKE_CROSSCOMPILING_EMULATOR="$WINE_EXE")
    # wine rifiuta un HOME che non e' suo ("'/tmp' is not owned by you"): tipico
    # nei container con --user. Prefix e home stanno nella build, che e'
    # ignorata da git.
    export WINEPREFIX="${WINEPREFIX:-$REPO/$BUILD/wineprefix}"
    export HOME="${HOME_OVERRIDE:-$REPO/$BUILD/winehome}"
    mkdir -p "$WINEPREFIX" "$HOME"
  fi

  echo "== compilo ($BUILD)"
  cmake -S . -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$REPO/docker/win-toolchain.cmake" \
        "${EMULATOR_ARG[@]}" "${NAM_ARG[@]}" >/dev/null
  cmake --build "$BUILD" -j "$JOINTS"

  if [ "$SKIP_WINE" != 1 ]; then
    echo "== test (ctest sotto Wine)"
    # I test che aprono un device audio non esistono in ctest: qui girano solo
    # quelli senza audio. midi_api/nam_api/midi_socket sono esclusi dal
    # CMakeLists su Windows (percorsi POSIX / AF_UNIX).
    ctest --test-dir "$BUILD" --output-on-failure
    echo "== smoke: --print-config su un preset del repo"
    wine "$BUILD/namzero-lite.exe" --print-config -p config/presets/plexi.json \
      | head -20 || true
  fi
  exit 0
fi

# ── host: costruisce l'immagine e la usa ──────────────────────────────────
if ! command -v docker >/dev/null 2>&1; then
  echo "docker non trovato: usa --no-docker su un host con mingw-w64 e wine" >&2
  exit 1
fi

echo "== immagine $IMAGE (mingw-w64 + wine64)"
docker build --platform linux/amd64 -f docker/Dockerfile.win-cross -t "$IMAGE" docker/

echo "== build in container"
# --user: i file generati nel volume restano dell'utente, non di root. Il
# wineprefix va quindi in /tmp (quello dell'immagine e' di root).
docker run --rm --platform linux/amd64 \
  -v "$REPO":/src -w /src \
  --user "$(id -u):$(id -g)" \
  -e WINEPREFIX= -e WINEDEBUG=-all \
  -e SKIP_WINE="$SKIP_WINE" -e JOINTS="$JOINTS" -e NAM_DIR="${NAM_DIR:-}" \
  "$IMAGE" ./scripts/build-win.sh --in-container ${NO_NAM:+--no-nam}
