#!/usr/bin/env bash
# Crea il pacchetto macOS completo: app desktop + plugin AU/VST3 (con server
# web e runtime Python dentro), pronto da distribuire.
#
# Uso:
#   ./scripts/package-mac.sh                 # build + pacchetto .pkg
#   ./scripts/package-mac.sh --no-build      # usa dist/ gia' costruito
#   ./scripts/package-mac.sh --no-test       # passa --no-test a build-mac.sh
#   ./scripts/package-mac.sh --zip           # crea anche la copia zip/cartella
#   ./scripts/package-mac.sh --python-runtime /percorso/python-standalone
#
# Produce:
#   dist/namzero-lite-<version>-macos-<arch>.pkg   installer macOS (Installer)
#   dist/namzero-lite-<version>-macos-<arch>/       copia per installazione manuale (con --zip)
#
# Il .pkg installa:
#   /Applications/namzero-lite.app
#   /Library/Audio/Plug-Ins/Components/namzero-lite.component (AU)
#   /Library/Audio/Plug-Ins/VST3/namzero-lite.vst3
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO"

[ "$(uname -s)" = "Darwin" ] || { echo "questo script e' per macOS" >&2; exit 1; }

BUILD=1
MAKE_ZIP=0
BUILD_ARGS=()
while [ $# -gt 0 ]; do
  case "$1" in
    --no-build) BUILD=0; shift ;;
    --zip) MAKE_ZIP=1; shift ;;
    --no-zip) MAKE_ZIP=0; shift ;;
    --no-test) BUILD_ARGS+=(--no-test); shift ;;
    --python-runtime)
      [ $# -ge 2 ] || { echo "serve il percorso dopo --python-runtime" >&2; exit 2; }
      BUILD_ARGS+=(--python-runtime "$2"); shift 2 ;;
    --python-runtime=*)
      BUILD_ARGS+=("$1"); shift ;;
    -h|--help) sed -n '2,19p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "opzione sconosciuta: $1" >&2; exit 2 ;;
  esac
done

if [ "$BUILD" = 1 ]; then
  if [ "${#BUILD_ARGS[@]}" -gt 0 ]; then
    ./scripts/build-mac.sh "${BUILD_ARGS[@]}"
  else
    ./scripts/build-mac.sh
  fi
fi

APP="dist/namzero-lite.app"
AU="dist/namzero-lite.component"
VST3="dist/namzero-lite.vst3"
for need in "$APP" "$AU" "$VST3"; do
  [ -d "$need" ] || {
    echo "manca $need: lancia prima ./scripts/build-mac.sh (con third_party/JUCE)" >&2
    exit 1
  }
done

VERSION="$(cat VERSION 2>/dev/null || echo 0.0.0)"
ARCH="$(uname -m)"
NAME="namzero-lite-${VERSION}-macos-${ARCH}"
STAGE="dist/${NAME}"

echo "== preparo il payload del pacchetto"
PKG_WORK="dist/.pkg-work-${NAME}"
PKG_ROOT="$PKG_WORK/root"
PKG_RES="$PKG_WORK/resources"
PKG_SCRIPTS="$PKG_WORK/scripts"
rm -rf "$PKG_WORK"
mkdir -p "$PKG_ROOT/Applications"
mkdir -p "$PKG_ROOT/Library/Audio/Plug-Ins/Components"
mkdir -p "$PKG_ROOT/Library/Audio/Plug-Ins/VST3"
mkdir -p "$PKG_RES" "$PKG_SCRIPTS"

cp -R "$APP" "$PKG_ROOT/Applications/namzero-lite.app"
cp -R "$AU" "$PKG_ROOT/Library/Audio/Plug-Ins/Components/namzero-lite.component"
cp -R "$VST3" "$PKG_ROOT/Library/Audio/Plug-Ins/VST3/namzero-lite.vst3"

# Firma ad-hoc del payload dopo la copia (le copie possono invalidare la firma).
if command -v codesign >/dev/null 2>&1; then
  codesign --force --deep --sign - "$PKG_ROOT/Applications/namzero-lite.app" >/dev/null 2>&1 || true
  codesign --force --deep --sign - "$PKG_ROOT/Library/Audio/Plug-Ins/Components/namzero-lite.component" >/dev/null 2>&1 || true
  codesign --force --deep --sign - "$PKG_ROOT/Library/Audio/Plug-Ins/VST3/namzero-lite.vst3" >/dev/null 2>&1 || true
fi

# Icona e logo dell'installer: l'icona del bundle (.icns) e il logo del
# progetto convertiti in PNG per la pagina di benvenuto (Installer usa WebKit).
if [ -f packaging/macos/namzero-lite.icns ] && command -v sips >/dev/null 2>&1; then
  sips -s format png -z 128 128 packaging/macos/namzero-lite.icns --out "$PKG_RES/icon.png" >/dev/null 2>&1 || true
fi
if [ -f assets/namzero-lite-logo-small.jpeg ] && command -v sips >/dev/null 2>&1; then
  sips -s format png -z 192 192 assets/namzero-lite-logo-small.jpeg --out "$PKG_RES/logo.png" >/dev/null 2>&1 || true
fi

# Testi dell'installer (benvenuto e conclusione), in italiano. Logo e icona
# sono incorporati come data URI: productbuild copia nelle risorse solo i file
# referenziati dal Distribution, non le immagini dentro l'HTML.
LOGO_URI=""
ICON_URI=""
if [ -f "$PKG_RES/logo.png" ]; then
  LOGO_URI="data:image/png;base64,$(base64 < "$PKG_RES/logo.png" | tr -d '\n')"
fi
if [ -f "$PKG_RES/icon.png" ]; then
  ICON_URI="data:image/png;base64,$(base64 < "$PKG_RES/icon.png" | tr -d '\n')"
fi
LOGO_IMG=""
ICON_IMG=""
if [ -n "$LOGO_URI" ]; then
  LOGO_IMG="<img src=\"$LOGO_URI\" width=\"128\" height=\"128\" alt=\"namzero-lite\">"
fi

if [ -n "$ICON_URI" ]; then
  ICON_IMG="<img src=\"$ICON_URI\" width=\"64\" height=\"64\" alt=\"namzero-lite\">"
fi
cat > "$PKG_RES/welcome.html" <<HTML
<html><body style="font-family:-apple-system,Helvetica,sans-serif;text-align:center">
$LOGO_IMG
<h2>namzero-lite</h2>
<p>Installa l'app desktop namzero-lite e i plugin AU/VST3 con la GUI web incorporata.</p>
<p>Verranno copiati:</p>
<ul style="text-align:left;display:inline-block">
<li><b>/Applications/namzero-lite.app</b> — app desktop / standalone</li>
<li><b>/Library/Audio/Plug-Ins/Components/namzero-lite.component</b> — plugin AU (GarageBand, Logic)</li>
<li><b>/Library/Audio/Plug-Ins/VST3/namzero-lite.vst3</b> — plugin VST3 (Reaper, ...)</li>
</ul>
<p>Serve la password di amministrazione per installare in /Applications e
/Library/Audio/Plug-Ins.</p>
</body></html>
HTML
cat > "$PKG_RES/conclusion.html" <<HTML
<html><body style="font-family:-apple-system,Helvetica,sans-serif;text-align:center">
$ICON_IMG
<h2>Installazione completata</h2>
<p><b>Plugin:</b> riavvia GarageBand (o il tuo DAW) e aggiungi
<i>Audio Units &rarr; Effect &rarr; namzero &rarr; namzero-lite</i> a una traccia.
La finestra del plugin mostra la GUI.</p>
<p><b>App desktop:</b> apri <i>namzero-lite.app</i> da Applicazioni. Al primo
avvio prepara l'ambiente Python e puo' chiedere il permesso microfono.</p>
<p>I bundle sono firmati in locale (ad-hoc): al primo avvio macOS puo'
chiedere di confermare con click destro &rarr; Apri.</p>
</body></html>
HTML

# Script postinstall: aggiorna il database LaunchServices per i plugin.
cat > "$PKG_SCRIPTS/postinstall" <<'SH'
#!/bin/sh
# I bundle sono gia' nei posti standard; si aggiorna solo il registro
# LaunchServices dei componenti audio, senza avviare nulla.
LSREG=/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister
if [ -x "$LSREG" ]; then
  "$LSREG" -f /Library/Audio/Plug-Ins/Components/namzero-lite.component >/dev/null 2>&1 || true
  "$LSREG" -f /Library/Audio/Plug-Ins/VST3/namzero-lite.vst3 >/dev/null 2>&1 || true
fi
exit 0
SH
chmod 0755 "$PKG_SCRIPTS/postinstall"

# Component package + distribution (prodotto finale .pkg).
COMP_PKG="$PKG_WORK/component.pkg"
DIST_XML="$PKG_WORK/distribution.xml"
OUTFILE="dist/${NAME}.pkg"
rm -f "$OUTFILE"

pkgbuild --root "$PKG_ROOT" \
  --identifier "net.namzero.lite.pkg" \
  --version "$VERSION" \
  --install-location "/" \
  --scripts "$PKG_SCRIPTS" \
  "$COMP_PKG" >/dev/null

cat > "$DIST_XML" <<XML
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="2">
  <title>namzero-lite</title>
  <options customize="never" require-scripts="false"/>
  <domains enable_anywhere="true" enable_currentUserHome="false" enable_localSystem="true"/>
  <choices-outline>
    <line choice="default"/>
  </choices-outline>
  <choice id="default" title="namzero-lite" visible="false">
    <pkg-ref id="net.namzero.lite.pkg"/>
  </choice>
  <pkg-ref id="net.namzero.lite.pkg" version="${VERSION}">component.pkg</pkg-ref>
  <welcome file="welcome.html"/>
  <conclusion file="conclusion.html"/>
</installer-gui-script>
XML

productbuild --distribution "$DIST_XML" \
  --resources "$PKG_RES" \
  --package-path "$PKG_WORK" \
  "$OUTFILE" >/dev/null

echo "== pacchetto pronto: $OUTFILE ($(du -sh "$OUTFILE" | cut -f1))"
echo "   installa con: doppio click (Installer) oppure: installer -pkg \"$REPO/$OUTFILE\" -target /"
if [ "$MAKE_ZIP" = 1 ]; then
  # zip della cartella di staging (facoltativo, per chi preferisce copiare a mano)
  STAGE="dist/${NAME}"
  rm -rf "$STAGE"
  mkdir -p "$STAGE/Plug-Ins"
  cp -R "$APP" "$STAGE/namzero-lite.app"
  cp -R "$AU" "$STAGE/Plug-Ins/namzero-lite.component"
  cp -R "$VST3" "$STAGE/Plug-Ins/namzero-lite.vst3"
  cat > "$STAGE/LEGGIMI.txt" <<EOF
namzero-lite ${VERSION} — macOS ${ARCH}
Installa con il pacchetto namzero-lite-${VERSION}-macos-${ARCH}.pkg, oppure
copiando a mano:
  namzero-lite.app -> /Applications (o ~/Applications)
  Plug-Ins/namzero-lite.component -> ~/Library/Audio/Plug-Ins/Components/
  Plug-Ins/namzero-lite.vst3 -> ~/Library/Audio/Plug-Ins/VST3/
EOF
  ( cd dist && zip -q -r -9 "${NAME}.zip" "${NAME}" )
  echo "   cartella/zip: dist/${NAME}/ (${NAME}.zip)"
fi
# Pulizia: il lavoro intermedio non serve piu' (KEEP_PKG_WORK=1 per debug).
if [ "${KEEP_PKG_WORK:-0}" = "1" ]; then
  echo "   work conservato: $PKG_WORK"
else
  rm -rf "$PKG_WORK"
fi
