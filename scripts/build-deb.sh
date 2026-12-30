#!/usr/bin/env bash
# Costruisce il pacchetto Debian `namzero-lite`.
#
# Layout prodotto:
#   /opt/namzero-lite/      binario, web/, scripts/, ble-bridge-py/, models/, docs/
#                           config -> /etc/namzero, irs -> /var/lib/namzero/irs
#   /etc/namzero/           configurazione factory, registrata come conffiles
#   /var/lib/namzero/       dati e stato (creata dal postinst)
#   /lib/systemd/system/    unit riscritte per /opt/namzero-lite
#   /usr/local/sbin/        namzero-ctl
#   /usr/bin/               namzero-lite-gui (launcher WebKitGTK)
#   /usr/share/applications/ + icons/hicolor/<N>x<N>/apps/
#   /etc/default/namzero    conffile con l'utente autorizzato a namzero-ctl
#   DEBIAN/templates+config debconf: modalita' desktop o service
#
# Uso:
#   ./scripts/build-deb.sh                       # arm64 (default, si lavora sul Pi)
#   ARCH=amd64 ./scripts/build-deb.sh            # .deb per il laptop
#   TARGETS=both ./scripts/build-deb.sh          # entrambe, per la release
#   ./scripts/build-deb.sh 0.2.0                 # versione esplicita
#   ARCH=arm64 EMULATED=1 ./scripts/build-deb.sh # arm64 con ctest (lento)
#   NAM_DIR=~/nam ./scripts/build-deb.sh
#
# Il binario viene compilato in un container, senza dipendenze sull'host:
#   amd64  -> ubuntu:24.04 nativo (veloce)
#   arm64  -> cross-compilazione con g++-aarch64 in un container x86_64
#             (~2 minuti; EMULATED=1 usa invece il container arm64 via qemu,
#             ~40 minuti, unico modo per eseguire ctest in aarch64)
# Il pacchetto viene poi creato con dpkg-deb nell'immagine di destinazione.
# Per arm64, se build-arm64/namzero-lite esiste gia' e non si chiede una
# ricompilazione, si riusa (anche quello prodotto da scripts/cross-build.sh).
set -euo pipefail
cd "$(dirname "$0")/.."
REPO="$PWD"

# Anche `docker run` puo' scrivere nella config di Docker: la si tiene nel
# workspace come fa scripts/cross-build.sh.
export DOCKER_CONFIG="${DOCKER_CONFIG:-$REPO/.docker}"

# TARGETS=both: questo processo non impacchetta, rilancia lo script per
# ciascuna architettura. La variabile NAMZERO_TARGET_CHILD evita il rilancio
# infinito: il figlio la vede impostata e prosegue normalmente.
if [ "${TARGETS:-}" = "both" ] && [ "${NAMZERO_TARGET_CHILD:-0}" != "1" ]; then
  rc=0
  for a in amd64 arm64; do
    echo "== target $a"
    NAMZERO_TARGET_CHILD=1 ARCH="$a" "$0" "$@" || rc=$?
  done
  exit "$rc"
fi

PKG=namzero-lite
# Default: arm64 mentre si sviluppa sulla Raspberry Pi. Il pacchetto amd64 si
# fa con ARCH=amd64 esplicito (o con TARGETS=both, che li costruisce entrambi
# in un colpo). Il motivo e' pratico: durante il lavoro su un solo dispositivo
# compilare anche l'altra architettura raddoppia il tempo senza che nessuno la
# usi; alla release si allineano tutte.
ARCH="${ARCH:-arm64}"
# TARGETS=both costruisce amd64 e arm64 in sequenza (per la release), invece
# di richiedere due invocazioni e ricordarsi la seconda.
TARGETS="${TARGETS:-}"
STAGE="$REPO/build-deb/root"
OUTDIR="$REPO/dist"

# Immagine e directory di build per architettura. La base segue la
# distribuzione di destinazione: Ubuntu 24.04 per il laptop, Debian bookworm
# per Raspberry Pi OS.
case "$ARCH" in
amd64)
  BASE_IMAGE="ubuntu:24.04"
  BUILD_DIR="build-amd64"
  # Su Ubuntu 24.04 ALSA si chiama libasound2-dev, come su Debian.
  BUILD_DEPS="build-essential cmake libasound2-dev"
  ;;
arm64)
  BASE_IMAGE="debian:bookworm"
  BUILD_DIR="build-arm64"
  BUILD_DEPS="build-essential cmake libasound2-dev"
  ;;
*)
  echo "errore: architettura non supportata: $ARCH (amd64, arm64)" >&2
  exit 2
  ;;
esac

BIN="$BUILD_DIR/namzero-lite"

VERSION="${1:-${VERSION:-}}"
if [ -z "$VERSION" ]; then
  VERSION="$(tr -d '[:space:]' <VERSION)"
fi
VERSION="${VERSION#v}"
if ! printf '%s' "$VERSION" | grep -Eq '^[0-9][A-Za-z0-9.+:~-]*$'; then
  echo "errore: versione Debian non valida: $VERSION" >&2
  exit 2
fi

# ── binario ────────────────────────────────────────────────────────────────
# SKIP_BUILD=1 usa quello che c'e' gia' in $BUILD_DIR (utile per ripacchettare
# senza ricompilare); FORCE_BUILD=1 ricompila anche se il binario c'e'.
#
# arm64: per default si CROSS-COMPILA. Il container emulato da qemu impiega
# ~40 minuti per questo progetto, il cross con g++-aarch64 circa 2: stesso
# risultato, perche' il codice e' scalare (nessuna intrinsics NEON) e il
# toolchain usa glibc/libasound del sysroot bookworm, come l'immagine di
# destinazione. EMULATED=1 torna al percorso emulato, che ha l'unico vantaggio
# di poter eseguire ctest in un ambiente aarch64.
cross_build_arm64() {
  local image="namzero-cross-arm64"
  local bdir="$BUILD_DIR/cross"
  # Come scripts/cross-build.sh: la config di Docker nel repo e builder
  # classico, che non passa da buildx.
  export DOCKER_CONFIG="${DOCKER_CONFIG:-$REPO/.docker}"
  export DOCKER_BUILDKIT=0

  if ! docker image inspect "$image" >/dev/null 2>&1; then
    echo "   costruisco l'immagine $image (una volta sola)"
    docker build -q -f docker/cross-arm64.dockerfile -t "$image" docker >/dev/null \
      || { echo "errore: build dell'immagine $image fallita" >&2; return 1; }
  fi

  # NAM_DIR opzionale, come nel percorso emulato: senza il core NAM lo slot
  # ampli resta disabilitato.
  local mounts=()
  local nam_arg=""
  if [ -n "${NAM_DIR:-}" ] && [ -d "${NAM_DIR}" ]; then
    mounts=(-v "$(cd "$NAM_DIR" && pwd):/nam:ro")
    nam_arg="-DNAM_DIR=/nam"
  elif [ -d "$REPO/.nam" ]; then
    mounts=(-v "$REPO/.nam:/nam:ro")
    nam_arg="-DNAM_DIR=/nam"
  fi

  # Directory di build separata da $BUILD_DIR: il CMakeCache del percorso
  # emulato punta a un altro compilatore, e mischiarli rompe cmake.
  # La crea l'host: su Linux il container scrive come root e senza questa
  # directory (e il chown finale) l'install del binario fallirebbe con
  # "Permission denied" sul runner di GitHub Actions.
  mkdir -p "$bdir"
  local host_uid host_gid
  host_uid="$(id -u)"
  host_gid="$(id -g)"
  docker run --rm -v "$REPO":/src "${mounts[@]}" -w /src "$image" bash -c "
    set -e
    cmake -S . -B $bdir -DCMAKE_BUILD_TYPE=Release \\
      -DCMAKE_TOOLCHAIN_FILE=/src/docker/aarch64-toolchain.cmake $nam_arg \\
      >/tmp/cfg.log 2>&1 || { tail -30 /tmp/cfg.log; exit 1; }
    cmake --build $bdir -j\"\$(nproc)\" >/tmp/build.log 2>&1 \\
      || { tail -40 /tmp/build.log; exit 1; }
    chown -R $host_uid:$host_gid $bdir 2>/dev/null || true
    echo '   build ok (cross aarch64)'
  " || return 1

  install -m 0755 "$bdir/namzero-lite" "$BIN"
}

# Un binario esistente NON basta: se e' piu' vecchio dei sorgenti il pacchetto
# conterrebbe il motore di ieri con la UI di oggi. E' successo davvero (UI con
# meter, binario senza i campi che il meter legge), e il sintomo era "le nuove
# funzioni non hanno effetto" invece di un errore. Qui si confronta la data del
# binario con il sorgente piu' recente.
newest_src() {
  find src CMakeLists.txt -type f \( -name '*.cpp' -o -name '*.h' -o -name 'CMakeLists.txt' \) \
    -newer "$1" -print -quit 2>/dev/null
}
stale() {
  [ -x "$1" ] || return 1              # non esiste: non e' "vecchio", e' assente
  [ -n "$(newest_src "$1")" ]          # c'e' un sorgente piu' recente
}
if stale "$BIN"; then
  echo "== ATTENZIONE: $BIN e' piu' vecchio dei sorgenti: ricompilo"
  echo "   (sorgente piu' recente: $(newest_src "$BIN"))"
  FORCE_BUILD=1
fi

if [ "${SKIP_BUILD:-0}" = "1" ] && [ -x "$BIN" ] && [ "${FORCE_BUILD:-0}" != "1" ]; then
  echo "== SKIP_BUILD=1: uso $BIN"
elif [ -x "$BIN" ] && [ "${FORCE_BUILD:-0}" != "1" ]; then
  echo "== $BIN gia' presente e aggiornato (FORCE_BUILD=1 per forzare)"
elif [ "$ARCH" = "arm64" ] && [ "${EMULATED:-0}" != "1" ]; then
  echo "== cross-compilo arm64 (container x86_64 con g++-aarch64)"
  cross_build_arm64 || { echo "errore: cross build fallita" >&2; exit 1; }
  # Il binario aarch64 non e' eseguibile sull'host: i test restano al percorso
  # amd64, che usa lo stesso codice. Per averli anche qui: EMULATED=1.
  echo "   nota: ctest non eseguito (aarch64 non eseguibile sull'host);"
  echo "         per la verifica completa: EMULATED=1 $0"
else
  echo "== compilo il motore in container $BASE_IMAGE ($ARCH$([ "${EMULATED:-0}" = "1" ] && echo ', emulato'))"
  # NAM_DIR opzionale: se c'e' un checkout del core NAM lo si monta in /nam,
  # cosi' lo slot ampli resta abilitato anche nel pacchetto.
  NAM_MOUNT=()
  NAM_ARG=()
  if [ -n "${NAM_DIR:-}" ] && [ -d "${NAM_DIR}" ]; then
    NAM_MOUNT=(-v "$(cd "$NAM_DIR" && pwd):/nam:ro")
    NAM_ARG=(-DNAM_DIR=/nam)
  elif [ -d "$REPO/.nam" ]; then
    NAM_MOUNT=(-v "$REPO/.nam:/nam:ro")
    NAM_ARG=(-DNAM_DIR=/nam)
  fi
  docker run --rm --platform "linux/$ARCH" \
    -v "$REPO":/src \
    "${NAM_MOUNT[@]}" \
    -w /src \
    "$BASE_IMAGE" bash -ec "
      export DEBIAN_FRONTEND=noninteractive
      apt-get update -qq >/dev/null
      apt-get install -y -qq $BUILD_DEPS >/dev/null
      cmake -S . -B $BUILD_DIR -DCMAKE_BUILD_TYPE=Release ${NAM_ARG[*]} >/tmp/cfg.log 2>&1 \
        || { tail -30 /tmp/cfg.log; exit 1; }
      cmake --build $BUILD_DIR -j\"\$(nproc)\" >/tmp/build.log 2>&1 \
        || { tail -40 /tmp/build.log; exit 1; }
      echo '   build ok'
      # I test girano solo se possono farlo (niente ALSA reale richiesta:
      # la suite e' di sola DSP). Un fallimento qui ferma il pacchetto.
      (cd $BUILD_DIR && ctest --output-on-failure >/tmp/ctest.log 2>&1) \
        || { tail -40 /tmp/ctest.log; exit 1; }
      echo '   ctest ok'
    "
fi

if [ ! -x "$BIN" ]; then
  echo "errore: $BIN non eseguibile" >&2
  exit 1
fi

# ── staging ────────────────────────────────────────────────────────────────
echo "== controllo sintattico del JS delle pagine"
./scripts/check-web-js.sh

echo "== staging $PKG $VERSION ($ARCH)"
rm -rf "$REPO/build-deb"
mkdir -p \
  "$STAGE/DEBIAN" \
  "$STAGE/opt/$PKG" \
  "$STAGE/etc/namzero/presets" \
  "$STAGE/usr/local/sbin" \
  "$STAGE/usr/bin" \
  "$STAGE/usr/share/applications" \
  "$STAGE/usr/share/icons/hicolor" \
  "$STAGE/etc/default" \
  "$STAGE/lib/systemd/system"

install -m 0755 "$BIN" "$STAGE/opt/$PKG/namzero-lite"

# Web UI e bridge Python: niente cache, niente file di sviluppo.
rsync -a --exclude '.DS_Store' --exclude '__pycache__' \
  web/ "$STAGE/opt/$PKG/web/"
rsync -a --exclude '.DS_Store' --exclude '__pycache__' \
  ble-bridge-py/ "$STAGE/opt/$PKG/ble-bridge-py/"

# Script runtime (quelli di build/deploy restano nel repo, non sul dispositivo).
mkdir -p "$STAGE/opt/$PKG/scripts"
for f in namzero-ctl wifi-connect.sh wifi_manager.py verify_presets.py \
         gboard_led_test.py notify.sh audio-tune.sh; do
  install -m 0755 "scripts/$f" "$STAGE/opt/$PKG/scripts/$f"
done
install -m 0755 scripts/namzero-ctl "$STAGE/usr/local/sbin/namzero-ctl"

# ── launcher desktop ───────────────────────────────────────────────────────
# La GUI sta in /usr/bin e parla con il motore via la socket di controllo;
# il .desktop e l'icona la fanno comparire nel menu applicazioni.
if [ -f packaging/launcher/namzero-lite-gui.py ]; then
  install -m 0755 packaging/launcher/namzero-lite-gui.py \
    "$STAGE/usr/bin/namzero-lite-gui"
else
  echo "ATTENZIONE: packaging/launcher/namzero-lite-gui.py assente: niente GUI" >&2
fi
if [ -f packaging/desktop/namzero-lite.desktop ]; then
  install -m 0644 packaging/desktop/namzero-lite.desktop \
    "$STAGE/usr/share/applications/namzero-lite.desktop"
else
  echo "ATTENZIONE: packaging/desktop/namzero-lite.desktop assente" >&2
fi
# Icona: PNG per ogni taglia in hicolor (l'icona del .desktop si chiama
# namzero-lite, e il tema la cerca in hicolor/<N>x<N>/apps/). Gli asset si
# generano da assets/ con scripts/make-icons.py e sono gia' nel repo.
icon_count=0
for icon in packaging/desktop/icons/hicolor/*/apps/namzero-lite.png; do
  [ -f "$icon" ] || continue
  rel="${icon#packaging/desktop/icons/hicolor/}"
  mkdir -p "$STAGE/usr/share/icons/hicolor/$(dirname "$rel")"
  install -m 0644 "$icon" "$STAGE/usr/share/icons/hicolor/$rel"
  icon_count=$((icon_count + 1))
done
if [ "$icon_count" -eq 0 ]; then
  echo "ATTENZIONE: nessuna icona in packaging/desktop/icons/hicolor/: il menu usera' quella di default" >&2
fi

# Modelli NAM di fabbrica: si prendono quelli presenti nel checkout (in git).
# Se mancano il pacchetto si crea comunque, ma il preset che li cita avvisa e
# va avanti.
mkdir -p "$STAGE/opt/$PKG/models"
if [ -d models ]; then
  rsync -a --exclude '.DS_Store' --exclude '*.zip' models/ "$STAGE/opt/$PKG/models/"
  # Gli zip sono archivi scaricati: il .nam che contengono va incluso, altrimenti
  # il pacchetto dipende da un'estrazione manuale che nessuno ha fatto.
  # (Nel repo attuale i due zip contengono copie identiche dei .nam gia'
  # presenti: l'estrazione non aggiunge nulla, ma rende il pacchetto corretto
  # anche quando gli zip portassero modelli nuovi.)
  while IFS= read -r -d '' z; do
    unzip -j -o -q "$z" '*.nam' -d "$STAGE/opt/$PKG/models/" 2>/dev/null || \
      echo "ATTENZIONE: non riesco a estrarre $z" >&2
  done < <(find models -name '*.zip' -print0)
fi
if ! find "$STAGE/opt/$PKG/models" -type f -name '*.nam' | grep -q .; then
  echo "ATTENZIONE: nessun modello .nam in models/: il pacchetto avra' solo i preset" >&2
fi

# IR di fabbrica. /opt/$PKG/irs e' un symlink a /var/lib/namzero/irs (dati
# utente, non ridistribuibili una volta caricati), quindi le IR del pacchetto
# vanno in una directory separata: irs-factory/. Il postinst le copia in
# /var/lib (modalita' servizio) e il launcher nella root per-utente (desktop).
# Senza questo i preset con IR non suonano: lo slot IR resta spento.
mkdir -p "$STAGE/opt/$PKG/irs-factory"
if [ -d irs ]; then
  # Solo .wav sciolti: i .zip sono archivi d'origine, li si estrae qui sotto.
  find irs -maxdepth 1 -type f -name '*.wav' -exec install -m 0644 {} \
    "$STAGE/opt/$PKG/irs-factory/" \;
  # Ogni .zip di IR contiene piu' varianti (posizione microfono, preamp).
  # Vanno incluse tutte: sono la scelta che l'utente fa da Impostazioni, e
  # senza di loro i preset che citano un nome specifico restano senza cassa.
  while IFS= read -r -d '' z; do
    unzip -j -o -q "$z" '*.wav' -d "$STAGE/opt/$PKG/irs-factory/" 2>/dev/null || \
      echo "ATTENZIONE: non riesco a estrarre $z" >&2
  done < <(find irs -name '*.zip' -print0)
  # Le varianti G12-EVH (80 file, dallo zip Celestion) non vengono usate da
  # nessun preset e gonfiano il pacchetto: fuori dal .deb.
  find "$STAGE/opt/$PKG/irs-factory" -maxdepth 1 -type f -name 'G12-EVH*' -delete
fi
ir_count="$(find "$STAGE/opt/$PKG/irs-factory" -name '*.wav' | wc -l | tr -d ' ')"
if [ "$ir_count" -eq 0 ]; then
  echo "ATTENZIONE: nessuna IR .wav in irs/: i preset che le citano suoneranno senza cassa" >&2
else
  echo "   IR incluse: $ir_count"
fi

# Config factory: solo i file richiesti, tutti registrati come conffiles.
cp config/presets.json config/midi.json config/wifi.json config/tone3000.json \
  "$STAGE/etc/namzero/"
cp config/presets/*.json "$STAGE/etc/namzero/presets/"

# Copia dei preset per il postinst: separata dai conffiles perche' il loro
# ruolo e' diverso. I file in /etc/namzero/presets sono la configurazione
# *dell'utente* (dpkg non li tocca su upgrade); copia in presets-factory e'
# il set della distribuzione, che il postinst puo' reinstallare o sovrascrivere
# secondo la scelta fatta in installazione. Se fosse la stessa directory, il
# postinst non avrebbe niente da cui copiare una volta che l'utente modifica.
mkdir -p "$STAGE/opt/$PKG/presets-factory"
cp config/presets/*.json "$STAGE/opt/$PKG/presets-factory/"
echo "   preset di fabbrica: $(ls "$STAGE/opt/$PKG/presets-factory" | wc -l | tr -d ' ')"

# Symlink: la config factory sta in /etc, le IR (non ridistribuibili) in
# /var/lib. In modalita' desktop il launcher copia /etc/namzero nella home;
# questi symlink servono alla modalita' servizio.
ln -s /etc/namzero "$STAGE/opt/$PKG/config"
ln -s /var/lib/namzero/irs "$STAGE/opt/$PKG/irs"

# VERSION: il launcher lo legge a runtime per mettere il numero nel titolo
# della finestra. Copiare il file (invece di compilare il numero dentro il
# launcher) evita che titolo e pacchetto possano divergere.
printf '%s\n' "$VERSION" >"$STAGE/opt/$PKG/VERSION"
chmod 0644 "$STAGE/opt/$PKG/VERSION"

# Documentazione utile a bordo e referenziata dalle unit.
install -m 0644 README.md "$STAGE/opt/$PKG/README.md"
mkdir -p "$STAGE/opt/$PKG/docs"
for f in ble.md presets.md rt-setup.md web.md midi.md g-board.md installer.md; do
  if [ -f "docs/$f" ]; then
    install -m 0644 "docs/$f" "$STAGE/opt/$PKG/docs/$f"
  fi
done

# Wheel opzionali per installazioni offline (cartella non presente di default).
if [ -d packaging/wheels ]; then
  mkdir -p "$STAGE/opt/$PKG/wheels"
  cp -a packaging/wheels/*.whl "$STAGE/opt/$PKG/wheels/" 2>/dev/null || true
fi

# Unit systemd riscritte per /opt/namzero-lite.
cp packaging/systemd/*.service "$STAGE/lib/systemd/system/"

# /etc/default con l'utente di namzero-ctl.
install -m 0644 packaging/namzero.default "$STAGE/etc/default/namzero"

# ── DEBIAN/ ────────────────────────────────────────────────────────────────
# Nota sul campo Depends in control.in: libasound2 esiste su Debian bookworm
# (Raspberry Pi OS) ma su Ubuntu 24.04 e' stato rinominato libasound2t64,
# quindi si dichiara l'alternativa. GTK/WebKit (desktop) e bluez/NetworkManager
# (servizio) stanno nei Recommends: metterli in Depends obbligherebbe il laptop
# a installare dnsmasq e il Pi a installare WebKit. I file control non
# ammettono commenti, per questo la spiegazione sta qui.
install -m 0755 packaging/postinst "$STAGE/DEBIAN/postinst"
install -m 0755 packaging/preinst "$STAGE/DEBIAN/preinst"
install -m 0755 packaging/prerm "$STAGE/DEBIAN/prerm"
install -m 0755 packaging/postrm "$STAGE/DEBIAN/postrm"
# debconf: templates + config. Il config decide la modalita' (e accetta
# NAMZERO_INSTALL_MODE dall'ambiente, che e' il gancio per install.sh).
install -m 0644 packaging/debconf/namzero-lite.templates "$STAGE/DEBIAN/templates"
install -m 0755 packaging/debconf/namzero-lite.config "$STAGE/DEBIAN/config"

INSTALLED_SIZE="$(du -sk "$STAGE" | awk '{print $1}')"
sed -e "s/@VERSION@/$VERSION/g" \
    -e "s/@ARCH@/$ARCH/g" \
    -e "s/@INSTALLED_SIZE@/$INSTALLED_SIZE/g" \
    packaging/control.in >"$STAGE/DEBIAN/control"
# Sul Pi/arm64 la modalita' predefinita e' service (headless): GTK/WebKit sono
# solo un extra per chi vuole la finestra desktop. Tenerli nei Recommends
# faceva scaricare ~250 MB di WebKit/ffmpeg anche dove non servono — e su
# liste apt vecchie produceva una raffica di 404. Su amd64 (desktop)
# restano Recommends.
if [ "$ARCH" = "arm64" ]; then
  python3 - "$STAGE/DEBIAN/control" <<'PYGUI'
import sys
p = sys.argv[1]
s = open(p).read()
old = ("Recommends: bluez, network-manager, dnsmasq-base, sudo, python3-gi,\n"
       " gir1.2-gtk-3.0, gir1.2-webkit2-4.1")
new = ("Recommends: bluez, network-manager, dnsmasq-base, sudo\n"
       "Suggests: python3-gi, gir1.2-gtk-3.0, gir1.2-webkit2-4.1")
assert old in s, "blocco Recommends non trovato in control"
open(p, "w").write(s.replace(old, new))
PYGUI
fi

{
  echo /etc/default/namzero
  echo /etc/namzero/midi.json
  echo /etc/namzero/presets.json
  echo /etc/namzero/tone3000.json
  echo /etc/namzero/wifi.json
  find "$STAGE/etc/namzero/presets" -maxdepth 1 -type f -name '*.json' \
    | sed "s#^$STAGE##" | sort
} >"$STAGE/DEBIAN/conffiles"

# Permessi uniformi nella staging (alcuni file del repo sono 0600).
find "$STAGE/etc" -type f -exec chmod 0644 {} +
find "$STAGE/etc" -type d -exec chmod 0755 {} +
find "$STAGE/lib" -type f -exec chmod 0644 {} +
chmod 0755 "$STAGE/opt/$PKG/namzero-lite" "$STAGE/usr/local/sbin/namzero-ctl"
find "$STAGE/opt/$PKG/scripts" -type f -exec chmod 0755 {} +
chmod 0755 "$STAGE/opt/$PKG/ble-bridge-py/run.sh" 2>/dev/null || true
find "$STAGE/opt/$PKG/web" "$STAGE/opt/$PKG/docs" -type f -exec chmod 0644 {} + 2>/dev/null || true
# Il bridge gira come utente namzero: ogni file dell'app deve essere leggibile
# (diversi .py nel repo sono 0600). Questo apre solo la lettura, non la
# scrittura; config e segreti stanno in /etc/namzero e non sono toccati.
find "$STAGE/opt/$PKG" -type f -exec chmod a+r {} +
find "$STAGE/opt/$PKG" -type d -exec chmod a+rx {} +
chmod 0644 "$STAGE/opt/$PKG/README.md"

# Coerenza: ogni conffile deve esistere nello staging.
while IFS= read -r c; do
  [ -f "$STAGE$c" ] || { echo "errore: conffile mancante $c" >&2; exit 1; }
done <"$STAGE/DEBIAN/conffiles"

mkdir -p "$OUTDIR"
DEB="$OUTDIR/${PKG}_${VERSION}_${ARCH}.deb"
rm -f "$DEB"

# dpkg-deb non esegue i binari del pacchetto: impacchetta solo file. Lo si
# usa nel container nativo (amd64) anche per arm64, cosi' non serve qemu/binfmt
# (assente sui runner GitHub Actions: "exec format error" con --platform arm64).
echo "== dpkg-deb in container $BASE_IMAGE ($ARCH)"
docker run --rm \
  -v "$REPO":/src \
  -w /src \
  "$BASE_IMAGE" \
  dpkg-deb --root-owner-group --build build-deb/root "dist/${PKG}_${VERSION}_${ARCH}.deb"

# Controlli minimi sul pacchetto creato.
docker run --rm \
  -v "$REPO/dist":/dist:ro \
  "$BASE_IMAGE" \
  sh -ec "
    dpkg-deb --info /dist/${PKG}_${VERSION}_${ARCH}.deb
    echo '--- conffiles ---'
    dpkg-deb --ctrl-tarfile /dist/${PKG}_${VERSION}_${ARCH}.deb | tar -xO ./conffiles
    echo '--- templates (domanda debconf) ---'
    dpkg-deb --ctrl-tarfile /dist/${PKG}_${VERSION}_${ARCH}.deb | tar -xO ./templates | head -8
    echo '--- layout (estratto) ---'
    dpkg-deb --contents /dist/${PKG}_${VERSION}_${ARCH}.deb | sed -n '1,30p'
  "

echo
echo "pronto: $DEB"
echo "installa con: sudo apt install ./$(basename "$DEB")"
echo "modalita' desktop:  sudo NAMZERO_INSTALL_MODE=desktop apt install ./$(basename "$DEB")"
echo "modalita' servizio: sudo NAMZERO_INSTALL_MODE=service apt install ./$(basename "$DEB")"
echo "cambia dopo:        sudo dpkg-reconfigure $PKG"
