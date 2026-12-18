#!/usr/bin/env python3
"""Launcher desktop di namzero-lite: GTK3 + WebKit2GTK, nessuna dipendenza pip.

Perche' esiste
--------------
Il motore apre config e file dei preset con percorsi *relativi alla propria
working directory*: "config/presets.json", "config/midi.json", "models/x.nam",
"irs/y.wav" (src/main.cpp). Nel pacchetto il motore sta in /opt/namzero-lite,
che e' di root: un utente normale non potrebbe ne' salvare le opzioni ne'
caricare preset. Il launcher ricostruisce quindi per-utente il layout che il
motore si aspetta e lo avvia con cwd = root dati:

    ~/.config/namzero/            config (copiata dalla factory al primo avvio)
    ~/.local/share/namzero/       root dati = cwd del motore
        config -> ~/.config/namzero
        models/
        irs/

Le pagine web restano condivise in /opt/namzero-lite/web: alla UI si passa
NAMZERO_ROOT=<root dati>, cosi' legge config/models/irs dalla root per-utente
mentre gli asset web non vengono duplicati.

Processi
--------
Motore e web server sono figli del launcher (subprocess.Popen) con stdout e
stderr in append su ~/.local/state/namzero/namzero-lite-gui.log: quando
qualcosa non parte c'e' un solo file da leggere, sia per l'utente sia per la
pagina di errore mostrata nella finestra. Alla chiusura i figli ricevono
SIGTERM e, dopo ~3 s, SIGKILL: un motore orfano terrebbe il lock
/tmp/namzero-lite.lock e il launcher successivo non potrebbe avviarne uno.

Windows
-------
La stessa logica gira anche su Windows, con il front-end pywebview/WebView2 di
packaging/windows/namzero-lite-win.py. Cambiano solo le posizioni, perche'
Windows ha due directory per-utente e non ha XDG:

    %APPDATA%\namzero\           config (copiata dalla factory al primo avvio)
    %LOCALAPPDATA%\namzero\      root dati = cwd del motore
        config -> %APPDATA%\namzero     (giunzione NTFS, non symlink)
        models\  irs\  state\            (log e cookie in state\)

Il pacchetto sta in %LOCALAPPDATA%\Programs\namzero-lite e il motore si chiama
namzero-lite.exe. Al posto di flock c'e' un byte-range lock su
%TEMP%\namzero-lite.lock (msvcrt.locking, come LockFileEx nel motore); i figli
stanno in un Job Object con JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE, cosi' se il
launcher muore male Windows chiude il motore invece di lasciarlo orfano a
tenere il lock.
"""

from __future__ import annotations

import argparse
import html
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request

try:
    import fcntl
except ImportError:  # pragma: no cover - solo Windows
    fcntl = None
    import msvcrt

# ── posizioni nel pacchetto ────────────────────────────────────────────────

# Vero su Windows: serve a distinguere i rami, non a spargere if nel codice.
_ON_WINDOWS = os.name == "nt"
# Costante Win32: CREATE_NO_WINDOW. I figli sono applicazioni console e non
# devono far comparire una finestra nera accanto a quella dell'app.
CREATE_NO_WINDOW = 0x08000000

# Directory dell'applicazione. Nel pacchetto Debian e' /opt/namzero-lite, in
# quello Windows %LOCALAPPDATA%\Programs\namzero-lite; NAMZERO_APP_DIR permette
# di puntare a un'installazione diversa (es. una copia di prova nella propria
# home, avviata senza sudo) senza duplicare il launcher.
_DEFAULT_APP_DIR = (
    os.path.join(os.environ.get("LOCALAPPDATA") or os.path.expanduser("~"),
                 "Programs", "namzero-lite")
    if _ON_WINDOWS else "/opt/namzero-lite"
)
APP_DIR = os.environ.get("NAMZERO_APP_DIR") or _DEFAULT_APP_DIR
# Il motore e' un eseguibile separato (non sta dentro il bundle PyInstaller):
# su Windows ha l'estensione, altrove no.
ENGINE = os.path.join(APP_DIR, "namzero-lite.exe" if _ON_WINDOWS else "namzero-lite")
WEB_SERVER = os.path.join(APP_DIR, "web", "server.py")
# Interprete con cui gira web/server.py. Su Windows non ne esiste uno di
# sistema: il front-end Windows lancia il proprio eseguibile con --web-server
# (vedi Launcher._web_command), quindi qui resta vuoto e non viene usato.
SYSTEM_PYTHON = "" if _ON_WINDOWS else "/usr/bin/python3"
# Lock esclusivo del motore: se e' preso, un secondo motore uscirebbe subito.
# Su Windows /tmp non esiste (e i file non si possono aprire con quel nome):
# il ramo WIN32 di src/main.cpp usa %TEMP%\namzero-lite.lock, e questo
# percorso deve restare identico al suo, altrimenti il controllo non vede il
# motore gia' avviato.
ENGINE_LOCK = (os.path.join(tempfile.gettempdir(), "namzero-lite.lock")
               if _ON_WINDOWS else "/tmp/namzero-lite.lock")

# Client_id pubblico dell'applicazione TONE3000 registrata per namzero-lite.
# E' una "publishable key": sicura da distribuire, non e' un segreto
# (i token di accesso sì, e vivono solo in tone3000.json).
T3K_DEFAULT_CLIENT_ID = "t3k_pub_QOuDudRAy_RjBkTR3MRmAShNt4MxuXbd"

HOST = "127.0.0.1"
DEFAULT_PORT = 8080
# Il motore deve aprire device e modelli: 10 s coprono un Pi Zero sotto carico.
WAIT_TIMEOUT_S = 10.0
POLL_MS = 200
TERM_TIMEOUT_S = 3.0
KILL_TIMEOUT_S = 1.0
# Quante porte successive provare se la preferita e' occupata da altri.
PORT_SCAN = 20


def root_refusal() -> str:
    """Messaggio di rifiuto se stiamo girando come root, altrimenti "".

    La GUI non deve funzionare da root: e' un'applicazione utente e da root
    cambiano tre cose, tutte sbagliate.

    1. HOME e' /root, quindi config_dir() crea /root/.config/namzero (una
       copia nuova dalla factory, con device "hw:XTONE"): il motore apre un
       device diverso da quello configurato e, se non c'e', resta in
       modalita' offline. Finestra normale, nessun suono.
    2. l'ambiente XDG di root non porta al bus di sessione: nemmeno un device
       "default" (PulseAudio/PipeWire) e' raggiungibile.
    3. si scrivono file di proprieta' di root nella home sbagliata, e gli
       avvisi at-spi/dconf (/root/.cache/at-spi/bus_0) sporcano il log.

    Non c'e' un override: non e' un caso limite da aggirare, e' un uso
    sbagliato. Per farla partire senza login esiste la modalita' servizio
    (systemd), che ha un utente di servizio dedicato.
    """
    # Su Windows non esiste root e os.geteuid non c'e': l'installazione e'
    # per-utente e chi lancia l'app e' gia' l'utente giusto. Su POSIX il
    # comportamento e' quello di sempre.
    if _ON_WINDOWS or os.geteuid() != 0:
        return ""
    hint = ""
    user = os.environ.get("SUDO_USER", "").strip()
    if user and user != "root":
        # Caso piu' comune: `sudo namzero-lite-gui`. Dire come togliere il sudo
        # evita che il messaggio sembri un vicolo cieco.
        hint = ("\n\nTogli il sudo: e' sufficiente\n  namzero-lite-gui\n"
                "oppure aprila dal menu applicazioni.")
    return (
        "non va avviata come root." + hint + "\n\n"
        "Da root la configurazione finisce in /root (una copia nuova, con il "
        "device di default) e l'audio della tua sessione non e' raggiungibile: "
        "la finestra si aprirebbe ma non si sentirebbe nulla.\n\n"
        "Non serve sudo: le capability realtime sono gia' sul binario, "
        "applicate dal pacchetto. Se ti serve che parta senza login, usa la "
        "modalita' servizio (systemd), che gira con l'utente dedicato namzero."
    )


# Il controllo sta PRIMA dell'import di GTK, non in main(): importare
# gi.repository.Gtk come root fa partire l'inizializzazione di GTK, che stampa
# gli avvisi at-spi/dconf su /root prima che si possa rifiutare. Qui si esce
# senza toccare GTK, e il messaggio resta l'unica cosa che si vede.
_root_err = root_refusal()
if _root_err:
    print("namzero-lite-gui: " + _root_err, file=sys.stderr)
    raise SystemExit(1)

# L'import di gi e' l'unico punto in cui la GUI puo' mancare del tutto: senza
# pygobject non c'e' nulla da fare, e un traceback non dice all'utente cosa
# installare. ValueError arriva da require_version quando il typelib esiste ma
# nella versione sbagliata (es. solo webkit2gtk-4.0).
GLib = Gtk = WebKit2 = None


def require_gtk() -> None:
    """Importa GTK/WebKitGTK alla prima finestra, non all'import del modulo.

    Motivo concreto: la logica di avvio (config, dati, processi figli) e' la
    stessa su ogni piattaforma, e il launcher macOS la riusa importando questo
    file. Un `import gi` in testa lo renderebbe impossibile, perche' su macOS
    GTK non c'e' e questo modulo uscirebbe prima di definire qualsiasi cosa.
    """
    global GLib, Gtk, WebKit2
    if Gtk is not None:
        return
    try:
        import gi

        gi.require_version("Gtk", "3.0")
        gi.require_version("WebKit2", "4.1")
        from gi.repository import GLib as _GLib
        from gi.repository import Gtk as _Gtk
        from gi.repository import WebKit2 as _WebKit2
    except (ImportError, ValueError) as exc:  # pragma: no cover - dipende dal sistema
        print(
            "namzero-lite-gui: manca GTK3/WebKit2GTK per Python 3 (%s).\n"
            "Installare: sudo apt install python3-gi gir1.2-gtk-3.0 gir1.2-webkit2-4.1"
            % exc,
            file=sys.stderr,
        )
        raise SystemExit(1)
    GLib, Gtk, WebKit2 = _GLib, _Gtk, _WebKit2


# Valori di GLib.SOURCE_*: sono letteralmente True/False, ma scriverli qui
# permette ai callback di funzionare anche senza GTK (front-end macOS).
SOURCE_CONTINUE = True
SOURCE_REMOVE = False


# ── directory XDG ──────────────────────────────────────────────────────────


def app_version() -> str:
    """Versione del pacchetto, letta da APP_DIR/VERSION.

    Letta a runtime e non compilata dentro il launcher: cosi' il numero mostrato
    nel titolo e' sempre quello del pacchetto installato, senza possibilita' di
    divergere. Se il file manca (checkout git senza installazione) si torna
    "namzero-lite" senza versione, invece di mostrare un numero inventato.
    """
    for name in ("VERSION", "version"):
        try:
            with open(os.path.join(APP_DIR, name)) as f:
                v = f.read().strip().lstrip("v")
                if v:
                    return v
        except OSError:
            continue
    return ""


def _xdg_dir(var: str, fallback: str) -> str:
    """Directory XDG: una variabile vuota o relativa vale come non impostata."""
    value = os.environ.get(var, "").strip()
    if not value or not os.path.isabs(value):
        value = os.path.expanduser(fallback)
    return value


def _win_dir(var: str, *fallback: str) -> str:
    """Directory per-utente di Windows: %APPDATA% o %LOCALAPPDATA%.

    Se la variabile manca (ambiente ridotto, processo avviato da un servizio)
    si ricade su ~\AppData\...: meglio un percorso strano nel log che un
    crash all'avvio.
    """
    value = os.environ.get(var, "").strip()
    if value and os.path.isabs(value):
        return value
    return os.path.join(os.path.expanduser("~"), *fallback)


def config_dir() -> str:
    """Config utente: %APPDATA%\\namzero su Windows, XDG altrove."""
    if _ON_WINDOWS:
        return os.path.join(_win_dir("APPDATA", "AppData", "Roaming"), "namzero")
    return os.path.join(_xdg_dir("XDG_CONFIG_HOME", "~/.config"), "namzero")


def data_dir() -> str:
    """Root dati (cwd del motore): %LOCALAPPDATA%\\namzero su Windows."""
    if _ON_WINDOWS:
        return os.path.join(_win_dir("LOCALAPPDATA", "AppData", "Local"), "namzero")
    return os.path.join(_xdg_dir("XDG_DATA_HOME", "~/.local/share"), "namzero")


def state_dir() -> str:
    """Log del launcher, cookie della WebView e stato one-shot.

    Su Windows non c'e' XDG_STATE_HOME: si usa una sottocartella della root
    dati, cosi' il log resta dentro %LOCALAPPDATA%\namzero (dove lo cerca chi
    legge la documentazione) senza spargere file nella cwd del motore, che e'
    la stessa directory.
    """
    if _ON_WINDOWS:
        return os.path.join(data_dir(), "state")
    return os.path.join(_xdg_dir("XDG_STATE_HOME", "~/.local/state"), "namzero")


# ── layout per-utente ──────────────────────────────────────────────────────


def factory_config_dirs() -> tuple[str, ...]:
    """Dove sta la config di fabbrica, in ordine di preferenza.

    /etc/namzero sono i conffiles del pacchetto; /opt/namzero-lite/config e'
    un symlink alla stessa directory e serve solo ai checkout git, dove /etc
    non e' stato scritto da nessun postinst.

    Su Windows /etc non esiste e non c'e' nessun postinst: la factory e' solo
    quella installata dall'installer in <app>\config.
    """
    if _ON_WINDOWS:
        return (os.path.join(APP_DIR, "config"),)
    return ("/etc/namzero", os.path.join(APP_DIR, "config"))


def ensure_config() -> tuple[str, bool]:
    """Crea ~/.config/namzero e la popola la prima volta.

    Una sorgente che risulta leggibile ma non copiabile (permessi, /etc
    smontato a meta', I/O error) non deve far crashare la GUI: si passa alla
    successiva e, se non resta nulla, si parte con la config vuota (il motore
    usa i suoi default). Si evita anche di copiare da una directory che *e'*
    gia' la destinazione, caso possibile se XDG_CONFIG_HOME punta dentro /etc.
    """
    cfg = config_dir()
    os.makedirs(cfg, exist_ok=True)
    if os.path.isfile(os.path.join(cfg, "presets.json")):
        return cfg, False
    target = os.path.realpath(cfg)
    for src in factory_config_dirs():
        try:
            if not os.path.isdir(src) or os.path.realpath(src) == target:
                continue
            shutil.copytree(src, cfg, dirs_exist_ok=True)
            return cfg, True
        except OSError:
            continue
    return cfg, False


def apply_asset_refresh() -> int:
    """Sostituisce preset, modelli e IR per-utente con quelli di fabbrica.

    Serve alla modalita' desktop quando in installazione si e' scelto di
    sovrascrivere: il postinst gira come root e non tocca la home, quindi
    lascia un file di richiesta che il launcher consuma al primo avvio.

    E' one-shot: il file viene rimosso dopo l'applicazione, altrimenti ogni
    avvio cancellerebbe le modifiche fatte nel frattempo. I preset esistenti
    vengono prima copiati in backups/ dentro la root dati, perche' qui non
    c'e' dpkg a fare da rete di sicurezza.
    """
    marker = os.path.join("/var/lib/namzero", "assets-refresh")
    if _ON_WINDOWS:
        # Il marker lo scrive il postinst del pacchetto Debian: su Windows non
        # esiste, e la richiesta di sostituzione arriva dall'installer solo se
        # un giorno la si implementera' li'. Qui non c'e' niente da applicare.
        return 0
    if not os.access(marker, os.R_OK):
        return 0
    # Il marker e' di root in /var/lib/namzero: l'utente non puo' cancellarlo,
    # quindi "one-shot" non si puo' ottenere rimuovendolo. Si ricorda invece
    # l'identita' del marker gia' applicato in uno stato per-utente: stesso
    # mtime e stessa dimensione = gia' fatto. Un nuovo pacchetto lo riscrive
    # (mtime diverso) e la richiesta torna valida.
    try:
        st = os.stat(marker)
        token = "%d:%d" % (st.st_mtime_ns, st.st_size)
    except OSError:
        return 0
    applied = os.path.join(state_dir(), "assets-refresh.applied")
    try:
        with open(applied) as f:
            if f.read().strip() == token:
                return 0      # gia' applicato: non si ripete a ogni avvio
    except OSError:
        pass
    data = data_dir()
    cfg = config_dir()
    copied = 0
    try:
        # Backup dei preset prima di sostituirli.
        presets_dir = os.path.join(cfg, "presets")
        if os.path.isdir(presets_dir):
            dest = os.path.join(data, "backups",
                                "presets-" + time.strftime("%Y%m%d-%H%M%S"))
            os.makedirs(dest, exist_ok=True)
            for name in os.listdir(presets_dir):
                if name.endswith(".json"):
                    try:
                        shutil.copy2(os.path.join(presets_dir, name), dest)
                    except OSError:
                        pass
        # Preset: la factory sta in APP_DIR/presets-factory.
        src = os.path.join(APP_DIR, "presets-factory")
        if os.path.isdir(src):
            os.makedirs(presets_dir, exist_ok=True)
            for name in os.listdir(src):
                if not name.endswith(".json"):
                    continue
                try:
                    shutil.copyfile(os.path.join(src, name),
                                    os.path.join(presets_dir, name))
                    copied += 1
                except OSError:
                    pass
        # Modelli e IR: le funzioni di seeding copiano solo se la directory e'
        # vuota, quindi qui si forza.
        for sub, src_dir, ext in (("models", os.path.join(APP_DIR, "models"), ".nam"),
                                  ("irs", os.path.join(APP_DIR, "irs-factory"), ".wav")):
            if not os.path.isdir(src_dir):
                continue
            dst = os.path.join(data, sub)
            os.makedirs(dst, exist_ok=True)
            for name in os.listdir(src_dir):
                if not name.endswith(ext):
                    continue
                try:
                    shutil.copyfile(os.path.join(src_dir, name),
                                    os.path.join(dst, name))
                    copied += 1
                except OSError:
                    pass
    except OSError:
        return 0
    try:
        os.makedirs(state_dir(), exist_ok=True)
        with open(applied, "w") as f:
            f.write(token)
    except OSError:
        pass
    return copied


def migrate_t3k_client() -> bool:
    """Sostituisce il vecchio segnaposto TONE3000 con il client_id predefinito.

    tone3000.json e' un conffile: chi aggiorna da una versione precedente si
    ritrova ancora "t3k_pub_ESEMPIO-SOSTITUISCI" nella propria config, e il
    login fallisce con "invalid_client" sembrando un guasto dell'app. Il
    postinst migra /etc/namzero, ma la config per-utente della modalita'
    desktop non la tocca nessuno: la si sistema qui.

    Si modifica solo il segnaposto: una key diversa (anche se sbagliata) e'
    una scelta dell'utente e non va sovrascritta. I token restano intatti.
    Ritorna True se il file e' stato cambiato.
    """
    path = os.path.join(config_dir(), "tone3000.json")
    try:
        with open(path) as f:
            cfg = json.load(f)
    except (OSError, ValueError):
        return False
    if "SOSTITUISCI" not in str(cfg.get("client_id", "")):
        return False
    cfg["client_id"] = T3K_DEFAULT_CLIENT_ID
    try:
        with open(path, "w") as f:
            json.dump(cfg, f, indent=2)
            f.write("\n")
    except OSError:
        return False
    return True


def ensure_data_root(cfg: str) -> tuple[str, bool]:
    """Prepara la root dati (cwd del motore) e il collegamento `config`.

    Il collegamento evita di tenere due copie della config: il motore scrive
    .last_slot e i preset salvati in `config/...`, e quei file devono essere
    gli stessi che la web UI mostra. Ritorna (root, config_collegata).

    Su Windows il collegamento e' una giunzione NTFS, non un symlink: vedi
    _ensure_config_link_win.
    """
    data = data_dir()
    os.makedirs(os.path.join(data, "models"), exist_ok=True)
    os.makedirs(os.path.join(data, "irs"), exist_ok=True)
    link = os.path.join(data, "config")
    target = os.path.realpath(cfg)
    if _ON_WINDOWS:
        return data, _ensure_config_link_win(link, cfg)

    if os.path.islink(link):
        if os.path.realpath(link) != target:
            os.unlink(link)
            os.symlink(cfg, link)
        return data, True
    if os.path.isdir(link):
        # Directory vera al posto del symlink (install vecchio o esperimento
        # manuale): la sostituiamo solo se e' vuota. Non cancelliamo mai file
        # dell'utente per "aggiustare" il layout.
        try:
            os.rmdir(link)
        except OSError:
            return data, False
        os.symlink(cfg, link)
        return data, True
    if os.path.lexists(link):
        os.unlink(link)
    os.symlink(cfg, link)
    return data, True


def _ensure_config_link_win(link: str, cfg: str) -> bool:
    """Collega <dati>\\config a %APPDATA%\\namzero su Windows.

    os.symlink esiste da Windows 10 ma richiede il privilegio
    SeCreateSymbolicLinkPrivilege (amministratore, oppure "Modalita'"
    sviluppatore attiva): un'applicazione per-utente senza UAC non puo'
    contare su nessuno dei due. Una giunzione NTFS (mklink /J) non richiede
    privilegi, funziona su qualunque volume NTFS locale - e %LOCALAPPDATA% lo
    e' sempre - e per il motore e' indistinguibile da una directory.

    Se anche la giunzione fallisce si resta senza collegamento e lo si dice
    nel log del launcher: il motore leggerebbe i suoi default e la UI un'altra
    config. Meglio rumoroso che silenzioso.
    """
    if os.path.lexists(link):
        if _is_reparse_point(link):
            # Giunzione o symlink: os.rmdir toglie il link, non il contenuto.
            try:
                os.rmdir(link)
            except OSError:
                return False
        elif os.path.isdir(link):
            # Directory vera (install vecchio o esperimento manuale): la
            # sostituiamo solo se e' vuota. Non cancelliamo mai file
            # dell'utente per "aggiustare" il layout.
            try:
                if os.listdir(link):
                    return False
                os.rmdir(link)
            except OSError:
                return False
        else:
            try:
                os.unlink(link)
            except OSError:
                return False
    if _create_junction(link, cfg):
        return True
    try:
        os.symlink(cfg, link, target_is_directory=True)
        return True
    except (OSError, NotImplementedError, AttributeError):
        return False


def _is_reparse_point(path: str) -> bool:
    """True se il percorso e' una giunzione o un symlink (Windows).

    os.path.islink non basta: le giunzioni non sono symlink per Python. Lo
    attributo FILE_ATTRIBUTE_REPARSE_POINT li copre entrambi.
    """
    try:
        st = os.lstat(path)
    except OSError:
        return False
    return bool(getattr(st, "st_file_attributes", 0) & 0x00000400)


def _create_junction(link: str, target: str) -> bool:
    """Crea una giunzione NTFS con `cmd /c mklink /J` (nessun privilegio)."""
    if not _ON_WINDOWS:
        return False
    try:
        proc = subprocess.run(
            ["cmd", "/c", "mklink", "/J", link, target],
            stdin=subprocess.DEVNULL, capture_output=True, text=True,
        )
    except OSError:
        return False
    return proc.returncode == 0 and os.path.isdir(link)


def seed_models(data: str) -> int:
    """Primo avvio: copia i modelli di fabbrica nella root per-utente.

    I preset citano "models/xxx.nam" relativi alla cwd del motore: senza una
    copia locale il preset non trova l'amplificatore. Si copiano solo i .nam,
    solo se la directory e' ancora vuota: gli upload della UI restano intatti.
    """
    return _seed_dir(os.path.join(APP_DIR, "models"),
                     os.path.join(data, "models"), (".nam",))


def seed_irs(data: str) -> int:
    """Primo avvio: copia le IR di fabbrica nella root per-utente.

    Stesso motivo dei modelli: i preset citano "irs/xxx.wav". Le IR di
    fabbrica stanno in irs-factory/ del pacchetto, non in irs/ (che e' un
    symlink ai dati utente). Senza questa copia lo slot IR resta spento e la
    chitarra suona senza cassa.
    """
    return _seed_dir(os.path.join(APP_DIR, "irs-factory"),
                     os.path.join(data, "irs"), (".wav",))


def _seed_dir(src: str, dst: str, exts) -> int:
    """Copia i file con quelle estensioni da src a dst, solo se dst e' vuota.

    Non si sovrascrive mai: se l'utente ha gia' caricato roba sua, quella
    resta. Il conteggio torna per il log.
    """
    try:
        if any(n.lower().endswith(exts) for n in os.listdir(dst)):
            return 0
    except OSError:
        return 0
    if not os.path.isdir(src):
        return 0
    copied = 0
    for name in sorted(os.listdir(src)):
        if not name.lower().endswith(exts):
            continue
        try:
            shutil.copy2(os.path.join(src, name), os.path.join(dst, name))
            copied += 1
        except OSError:
            continue
    return copied


# ── rete e lock del motore ─────────────────────────────────────────────────


def resolve_port(forced=None) -> int:
    """Porta preferita: --port, NAMZERO_WEB_PORT, altrimenti 8080."""
    if forced is not None:
        port = int(forced)
        if not 1 <= port <= 65535:
            raise ValueError("--port fuori intervallo: %d" % port)
        return port
    raw = os.environ.get("NAMZERO_WEB_PORT", "").strip()
    if not raw:
        return DEFAULT_PORT
    try:
        port = int(raw, 10)
    except ValueError:
        raise ValueError("NAMZERO_WEB_PORT non numerica: %r" % raw)
    if not 1 <= port <= 65535:
        raise ValueError("NAMZERO_WEB_PORT fuori intervallo: %d" % port)
    return port


def port_is_open(port: int) -> bool:
    """True se qualcuno e' in ascolto: si usa connect, non bind.

    Il bind direbbe solo "porta libera adesso"; il connect dice anche che il
    server gia' avviato risponde, che e' quello che serve alla WebView.
    """
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.settimeout(0.25)
    try:
        return sock.connect_ex((HOST, port)) == 0
    except OSError:
        return False
    finally:
        sock.close()


def probe_namzero(port: int):
    """Identita' del servizio in ascolto, o None se non e' nostro.

    Non basta sapere che la porta e' occupata: se ci risponde qualcos'altro
    (un container, un altro server di sviluppo) la WebView mostrerebbe la sua
    pagina e sembrerebbe che la UI "non si connetta", mentre motore e MIDI
    continuano a funzionare. Si chiede /api/ping, che risponde solo un
    namzero-lite abbastanza recente: un server vecchio senza l'endpoint viene
    trattato come estraneo, che e' la scelta prudente.
    """
    url = "http://%s:%d/api/ping" % (HOST, port)
    try:
        with urllib.request.urlopen(url, timeout=0.6) as resp:
            if resp.status != 200:
                return None
            data = json.loads(resp.read(4096).decode("utf-8", "replace"))
    except (OSError, ValueError):
        return None
    if isinstance(data, dict) and data.get("app") == "namzero-lite":
        return data
    return None


def engine_running() -> bool:
    """True se un altro motore tiene il lock del motore.

    Il motore prende un lock esclusivo non bloccante sul file e lo tiene per
    tutta la sua vita: proviamo lo stesso lock e lo rilasciamo subito (close).
    Se due launcher partono nello stesso istante la gara la vince un motore
    solo, e il secondo esce da solo come previsto; qui evitiamo solo il caso
    normale, cioe' il servizio systemd gia' attivo su Linux o un motore
    rimasto acceso da un'altra finestra su Windows.
    """
    try:
        fd = os.open(ENGINE_LOCK, os.O_RDWR | os.O_CREAT, 0o666)
    except PermissionError:
        # Windows: il ramo WIN32 del motore apre il file senza condivisione
        # mentre tiene il lock, quindi il nostro open fallisce con EACCES.
        # Per un file creato da noi in %TEMP% non c'e' altro motivo.
        return _ON_WINDOWS
    except OSError:
        return False
    try:
        if _ON_WINDOWS:
            return not _windows_take_lock(fd)
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        return True
    finally:
        os.close(fd)  # il lock si libera con la chiusura
    return False


def _windows_take_lock(fd: int) -> bool:
    """Prova un byte-range lock come fara' il motore. True se l'ha preso.

    msvcrt.locking blocca 1 byte dalla posizione corrente; il contenuto del
    file (il PID) non viene toccato. LockFileEx accetta regioni oltre la fine
    del file, quindi va bene anche su un file appena creato e vuoto. Il lock
    viene rilasciato subito: qui interessa solo la risposta.
    """
    try:
        os.lseek(fd, 0, os.SEEK_SET)
        msvcrt.locking(fd, msvcrt.LK_NBLCK, 1)
    except OSError:
        return False
    try:
        os.lseek(fd, 0, os.SEEK_SET)
        msvcrt.locking(fd, msvcrt.LK_UNLCK, 1)
    except OSError:
        pass
    return True


# ── pagine HTML inline ─────────────────────────────────────────────────────


def _page(body: str) -> str:
    """Involucro comune: tema scuro, niente risorse esterne (anche offline)."""
    return (
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
        "<title>namzero-lite</title><style>"
        "html,body{height:100%;margin:0}"
        "body{display:flex;align-items:center;justify-content:center;"
        "background:#16181d;color:#e6e8eb;"
        "font:15px/1.6 system-ui,-apple-system,'Segoe UI',sans-serif}"
        ".box{max-width:640px;padding:28px 32px;text-align:left}"
        "h1{margin:0 0 8px;font-size:20px;font-weight:600}"
        "p{margin:8px 0}.muted{color:#9aa3ad;font-size:13px}"
        "code,pre{font-family:ui-monospace,Menlo,Consolas,monospace;font-size:12.5px}"
        "pre{background:#0f1115;border:1px solid #2a2f38;border-radius:8px;"
        "padding:10px 12px;overflow-x:auto;color:#cfd6de}"
        ".wave{color:#f0a33a;letter-spacing:6px;font-size:34px;margin-bottom:10px}"
        "</style></head><body><div class=\"box\">" + body + "</div></body></html>"
    )


def splash_html(port: int) -> str:
    return _page(
        "<div class=\"wave\">\u2581\u2583\u2585\u2587\u2585\u2583\u2581</div>"
        "<h1>avvio in corso</h1>"
        "<p>attendo la web UI su <code>%s:%d</code> (max %d s)&hellip;</p>"
        "<p class=\"muted\">il primo avvio copia config e modelli nella tua "
        "home e pu&ograve; richiedere qualche secondo.</p>"
        % (HOST, port, int(WAIT_TIMEOUT_S))
    )


def _manual_commands(log_path: str) -> tuple[str, str]:
    """Comandi da copiare nella pagina d'errore: (comando log, avvio manuale).

    Sono l'unica cosa che l'utente puo' fare senza indovinare. Su Windows
    `tail` e `/usr/bin/python3` non esistono, e il motore si chiama con
    l'estensione: la pagina mostra i comandi giusti per la piattaforma invece
    di quelli del pacchetto Debian (che restano identici, carattere per
    carattere, su Linux e macOS).
    """
    if _ON_WINDOWS:
        log_cmd = ("powershell -NoProfile -Command \"Get-Content -Tail 60 "
                   "'%s'\"" % log_path)
        manual = ("cd /d %s\r\n\"%s\"\r\n\r\n"
                  "in un secondo terminale:\r\n"
                  "set NAMZERO_ROOT=%s\r\n\"%s\" --web-server"
                  % (data_dir(), ENGINE, data_dir(), sys.executable))
        return log_cmd, manual
    log_cmd = "tail -n 60 %s" % log_path
    manual = ("cd %s && /opt/namzero-lite/namzero-lite\n"
              "NAMZERO_ROOT=%s /usr/bin/python3 /opt/namzero-lite/web/server.py"
              % (data_dir(), data_dir()))
    return log_cmd, manual


def error_html(
    port: int, log_path: str, detail: str, engine_state: str, web_external: bool
) -> str:
    log = html.escape(log_path)
    log_cmd, manual = _manual_commands(log_path)
    server_note = (
        "<p class=\"muted\">La porta era gi&agrave; occupata: la finestra si "
        "&egrave; collegata al web server esistente.</p>"
        if web_external
        else ""
    )
    return _page(
        "<div class=\"wave\">\u2581\u2583\u2585\u2587\u2585\u2583\u2581</div>"
        "<h1>web UI non raggiungibile</h1>"
        "<p>%s</p>"
        "<p>Indirizzo: <code>http://%s:%d/</code><br>"
        "Motore: %s</p>"
        "%s"
        "<p>Log di motore e web server:</p><pre>%s</pre>"
        "<p class=\"muted\">Per capire cosa &egrave; successo:</p>"
        "<pre>%s</pre>"
        "<p class=\"muted\">Avvio manuale (per isolare il problema):</p>"
        "<pre>%s</pre>"
        % (
            html.escape(detail),
            HOST,
            port,
            html.escape(engine_state),
            server_note,
            log,
            html.escape(log_cmd),
            html.escape(manual),
        )
    )


# ── Job Object (Windows) ──────────────────────────────────────────────────

# Da winnt.h. Il valore e' scritto qui invece di importarlo: non c'e' un
# binding stdlib di queste costanti.
JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE = 0x00002000
JOB_OBJECT_EXTENDED_LIMIT_INFORMATION = 9


class _KillJob:
    """Job Object Windows con KILL_ON_JOB_CLOSE: la rete sotto i figli.

    Perche' serve: su Windows non c'e' SIGKILL affidabile per un albero di
    processi. Se il launcher muore male (crash, kill dal Task Manager, chiusura
    sessione) un motore avviato da lui resta vivo, tiene il lock e il device
    audio, e il launcher successivo non riesce ad avviarne uno. Con i figli
    dentro un Job Object con questo flag il kernel li chiude quando l'ultimo
    handle del job si chiude, cioe' quando il launcher sparisce.

    Il job e' nostro e contiene solo i figli che ci assegniamo: non tocca gli
    altri processi dell'utente. Su POSIX la classe non viene istanziata.
    """

    def __init__(self):
        self._handle = None
        self._kernel32 = None
        if not _ON_WINDOWS:
            return
        try:
            import ctypes
            from ctypes import wintypes
        except ImportError:  # pragma: no cover - solo piattaforme senza ctypes
            return

        class IO_COUNTERS(ctypes.Structure):
            _fields_ = [(name, ctypes.c_ulonglong) for name in (
                "ReadOperationCount", "WriteOperationCount",
                "OtherOperationCount", "ReadTransferCount",
                "WriteTransferCount", "OtherTransferCount")]

        class BASIC_LIMIT(ctypes.Structure):
            _fields_ = [
                ("PerProcessUserTimeLimit", ctypes.c_int64),
                ("PerJobUserTimeLimit", ctypes.c_int64),
                ("LimitFlags", wintypes.DWORD),
                ("MinimumWorkingSetSize", ctypes.c_size_t),
                ("MaximumWorkingSetSize", ctypes.c_size_t),
                ("ActiveProcessLimit", wintypes.DWORD),
                ("Affinity", ctypes.c_size_t),
                ("PriorityClass", wintypes.DWORD),
                ("SchedulingClass", wintypes.DWORD),
            ]

        class EXTENDED_LIMIT(ctypes.Structure):
            _fields_ = [
                ("BasicLimitInformation", BASIC_LIMIT),
                ("IoInfo", IO_COUNTERS),
                ("ProcessMemoryLimit", ctypes.c_size_t),
                ("JobMemoryLimit", ctypes.c_size_t),
                ("PeakProcessMemoryUsed", ctypes.c_size_t),
                ("PeakJobMemoryUsed", ctypes.c_size_t),
            ]

        try:
            kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        except (AttributeError, OSError):
            # Non-Windows (o kernel32 non caricabile): si resta senza job e la
            # chiusura torna a dipendere da terminate()/kill().
            return
        # argtypes/restype espliciti: senza, un HANDLE a 64 bit verrebbe
        # troncato a int a 32 bit e AssignProcessToJobObject fallirebbe.
        kernel32.CreateJobObjectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
        kernel32.CreateJobObjectW.restype = wintypes.HANDLE
        kernel32.SetInformationJobObject.argtypes = [
            wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
        kernel32.SetInformationJobObject.restype = wintypes.BOOL
        kernel32.AssignProcessToJobObject.argtypes = [
            wintypes.HANDLE, wintypes.HANDLE]
        kernel32.AssignProcessToJobObject.restype = wintypes.BOOL
        kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
        kernel32.CloseHandle.restype = wintypes.BOOL

        handle = kernel32.CreateJobObjectW(None, None)
        if not handle:
            return
        info = EXTENDED_LIMIT()
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        if not kernel32.SetInformationJobObject(
                handle, JOB_OBJECT_EXTENDED_LIMIT_INFORMATION,
                ctypes.byref(info), ctypes.sizeof(info)):
            kernel32.CloseHandle(handle)
            return
        self._kernel32 = kernel32
        self._handle = handle

    @property
    def active(self) -> bool:
        return self._handle is not None

    def assign(self, proc) -> bool:
        """Mette un processo figlio dentro il job. False se non ci riesce."""
        if self._handle is None:
            return False
        try:
            handle = int(proc._handle)  # attributo di subprocess.Popen su Windows
        except (AttributeError, TypeError, ValueError):
            return False
        return bool(self._kernel32.AssignProcessToJobObject(self._handle, handle))

    def close(self) -> None:
        """Chiude il job: i processi rimasti dentro vengono terminati."""
        if self._handle is None:
            return
        handle, self._handle = self._handle, None
        try:
            self._kernel32.CloseHandle(handle)
        except Exception:  # pragma: no cover - non deve mai far cadere l'uscita
            pass


def _open_kill_job():
    """Job Object di kill-on-close, o None su POSIX (dove non serve)."""
    if not _ON_WINDOWS:
        return None
    job = _KillJob()
    return job if job.active else None


# ── launcher ───────────────────────────────────────────────────────────────


class Launcher:
    """Finestra + processi figli. Un solo ciclo: Gtk.main() e GLib.timeout_add.

    Niente thread: ogni attesa (porta pronta, figli chiusi) e' un timeout sul
    main loop, cosi' la finestra resta disegnata anche mentre si aspetta.
    """

    def __init__(self, args):
        self.args = args
        self.port = resolve_port(getattr(args, "port", None))
        self.url = "http://%s:%d/" % (HOST, self.port)
        self.log_path = os.path.join(state_dir(), "namzero-lite-gui.log")
        self.data = ""
        self.window = None
        self.view = None
        self.engine = None
        self.web = None
        self.web_external = False
        # Due scadenze separate: l'attesa della porta e la chiusura dei
        # figli non devono mai sovrascriversi (una finestra chiusa durante
        # l'avvio userebbe la scadenza sbagliata).
        self._wait_deadline = 0.0
        self._shutdown_deadline = 0.0
        self._children = []
        self._shutting_down = False
        self._force_killed = False
        self._warn_dialog = None
        # Job Object Windows: la vita dei figli e' legata alla nostra. Su
        # POSIX resta None e la chiusura passa da terminate()/kill().
        self._job = _open_kill_job()

    # ── ciclo di vita ─────────────────────────────────────────────────────

    def _choose_port(self) -> str:
        """Sceglie la porta per la nostra istanza; "" se tutto ok.

        La sola presenza di un listener non basta: se su 8080 risponde un
        altro servizio la WebView ne mostra la pagina e sembra che la UI "non
        si connetta", mentre motore e MIDI continuano a funzionare da soli.

          - namzero-lite con la stessa root dati  -> lo riuso (niente doppioni)
          - namzero-lite con dati diversi         -> porta successiva
          - qualunque altra cosa                  -> porta successiva
          - porta libera                          -> la uso
        """
        preferred = self.port
        info = probe_namzero(preferred)
        if info is not None:
            same_root = (os.path.realpath(info.get("root") or "")
                         == os.path.realpath(self.data))
            if same_root:
                self.web_external = True
                self._note(
                    "porta %d: web server namzero gia' attivo sugli stessi "
                    "dati (pid %s), lo riuso" % (preferred, info.get("pid"))
                )
                return ""
            self._note(
                "porta %d: c'e' un namzero-lite con dati diversi (%s): "
                "ne avvio uno mio altrove" % (preferred, info.get("root"))
            )
        elif port_is_open(preferred):
            self._note(
                "porta %d occupata da un servizio che non e' namzero-lite: "
                "cerco una porta libera" % preferred
            )
        else:
            return ""

        for cand in range(preferred + 1, min(preferred + 1 + PORT_SCAN, 65536)):
            if not port_is_open(cand):
                self.port = cand
                self.url = "http://%s:%d/" % (HOST, cand)
                self._note("uso la porta %d" % cand)
                return ""
        return (
            "le porte da %d a %d sono tutte occupate: liberane una o "
            "avvia con --port N"
            % (preferred, min(preferred + PORT_SCAN, 65535))
        )

    def prepare(self) -> bool:
        """Config, dati e figli: tutto cio' che non dipende dalla finestra.

        Separato da run() perche' il launcher macOS usa esattamente questa
        parte e sostituisce solo il ciclo grafico. Ritorna False se non c'e'
        niente da mostrare (porta occupata): l'errore e' gia' stato caricato
        nella vista.
        """
        os.makedirs(state_dir(), exist_ok=True)
        self._note("avvio: porta %d, log %s" % (self.port, self.log_path))

        cfg, seeded = ensure_config()
        if seeded:
            self._note("config per-utente creata in %s" % cfg)
        if migrate_t3k_client():
            self._note(
                "client_id TONE3000 aggiornato dal segnaposto al valore predefinito"
            )
        self.data, linked = ensure_data_root(cfg)
        if not linked:
            self._note(
                "ATTENZIONE: %s/config non e' un symlink a %s"
                % (self.data, cfg)
            )
        copied = seed_models(self.data)
        if copied:
            self._note(
                "%d modelli di fabbrica copiati in %s/models" % (copied, self.data)
            )
        irs = seed_irs(self.data)
        if irs:
            self._note(
                "%d IR di fabbrica copiate in %s/irs" % (irs, self.data)
            )
        # Dopo il seeding iniziale: se in installazione si e' scelto di
        # sovrascrivere, il postinst ha lasciato una richiesta one-shot.
        refreshed = apply_asset_refresh()
        if refreshed:
            self._note(
                "%d file di fabbrica sostituiti (richiesta dell'installazione), "
                "backup dei preset in %s/backups" % (refreshed, self.data)
            )

        # Gli handler vanno installati prima del primo figlio: un SIGTERM in
        # mezzo all'avvio deve comunque chiudere quello che e' gia' partito.
        self._install_signal_handlers()

        # La porta si sceglie DOPO aver preparato la root dati: il riuso di un
        # server gia' attivo dipende dal fatto che serva gli stessi dati.
        port_err = self._choose_port()
        if port_err:
            self._note("ERRORE: " + port_err)
            self._load_html(
                error_html(self.port, self.log_path, port_err,
                           "non avviato", False)
            )
            return False

        if not self.web_external:
            self._start_web()

        if getattr(self.args, "no_engine", False):
            self._note("--no-engine: motore non avviato")
        elif getattr(self.args, "auto_engine", False):
            if engine_running():
                self._note(
                    "motore gia' attivo (lock %s): non ne avvio un secondo"
                    % ENGINE_LOCK
                )
                self._warn_engine_running()
            else:
                self._start_engine()
        else:
            # Default dall'era plugin (PIANO_PLUGIN.md I5): l'app e' la GUI
            # dei plugin, e un motore locale e' CPU sottratta al DAW. Il
            # motore standalone si avvia su richiesta (menu/bottone:
            # request_engine) — la web UI lo vede appena ascolta.
            self._note(
                "motore non avviato (modalita' GUI): avvialo dal menu per "
                "suonare standalone"
            )

        self._wait_deadline = time.monotonic() + WAIT_TIMEOUT_S
        return True

    def run(self) -> None:
        """Ciclo grafico GTK: finestra, avvio, polling."""
        require_gtk()
        self._build_window()
        self.window.show_all()
        if not self.prepare():
            self._main_loop()
            return
        self._schedule(POLL_MS, self._poll_ready)
        self._main_loop()
        self._note("uscita")

    # ── pezzi che il front-end macOS sostituisce ──────────────────────────
    # Il ciclo grafico e' l'unica cosa che cambia davvero fra GTK e WKWebView:
    # tutto il resto (figli, attese, chiusura) resta in questa classe.

    def _main_loop(self) -> None:
        Gtk.main()

    def _schedule(self, ms: int, callback):
        return GLib.timeout_add(ms, callback)

    def _quit_main_loop(self) -> None:
        Gtk.main_quit()

    def _close_window(self) -> None:
        if self.window is not None:
            self.window.destroy()
        else:
            self._begin_shutdown()

    def _load_html(self, html: str) -> None:
        self.view.load_html(html, "file:///")

    def _load_url(self, url: str) -> None:
        self.view.load_uri(url)

    def _build_window(self) -> None:
        window = Gtk.Window()
        v = app_version()
        # Il numero nel titolo serve a non confondere versioni diverse quando
        # si prova una copia di sviluppo accanto a quella installata: prima
        # erano indistinguibili.
        window.set_title("namzero-lite v" + v if v else "namzero-lite")
        window.set_default_size(1100, 800)
        # Nome dell'icona, non un file: l'icona e' installata in hicolor come
        # namzero-lite (PNG a piu' taglie), cosi' il tema puo' fornirne una sua.
        window.set_icon_name("namzero-lite")
        window.set_position(Gtk.WindowPosition.CENTER)
        window.connect("destroy", self._on_destroy)

        self.view = self._make_webview()
        if self.args.debug:
            # Ispettore e console servono solo a chi passa --debug.
            self.view.get_settings().set_enable_developer_extras(True)
        window.add(self.view)
        self.window = window
        self.view.load_html(splash_html(self.port), "file:///")

    def _make_webview(self):
        """WebView con i cookie su disco.

        Il login TONE3000 nel flusso con redirect avviene nel *browser*, non nel
        motore: la sessione salvata in config/tone3000.json e' un'altra cosa.
        Con la WebView predefinita i cookie vivevano in memoria e morivano con
        la finestra, quindi ogni volta che si sceglieva un tono TONE3000
        richiedeva di nuovo le credenziali, come se il login precedente non
        fosse mai avvenuto.

        Con lo storage SQLite i cookie sopravvivono alla chiusura della GUI.
        Se il contesto personalizzato non si puo' creare (versione di WebKit
        diversa, permessi sulla directory) si ricade sulla WebView normale:
        meglio un login da rifare che una GUI che non parte.
        """
        try:
            path = os.path.join(state_dir(), "webkit-cookies.sqlite")
            os.makedirs(os.path.dirname(path), exist_ok=True)
            ctx = WebKit2.WebContext()
            cookies = ctx.get_cookie_manager()
            cookies.set_persistent_storage(
                path, WebKit2.CookiePersistentStorage.SQLITE)
            self._note("cookie del browser salvati in %s" % path)
            return WebKit2.WebView.new_with_context(ctx)
        except Exception as exc:
            self._note("cookie persistenti non disponibili (%s)" % exc)
            return WebKit2.WebView()

    # ── figli ─────────────────────────────────────────────────────────────

    def _spawn(self, cmd: list[str], env: dict, cwd: str, label: str):
        """Avvia un figlio con stdout/stderr sullo stesso log in append.

        POSIX: start_new_session isola il figlio dal nostro process group, un
        Ctrl-C nel terminale arriva solo al launcher, che chiude i figli in
        ordine (SIGTERM, poi SIGKILL) invece di lasciarli a meta'
        inizializzazione.

        Windows: i figli sono applicazioni console e vengono creati con
        CREATE_NO_WINDOW (nessuna finestra nera accanto a quella dell'app) e
        subito assegnati al Job Object, cosi' non possono sopravvivere al
        launcher.
        """
        with open(self.log_path, "a", encoding="utf-8", buffering=1) as log:
            log.write(
                "\n=== %s %s: %s (cwd=%s)\n"
                % (time.strftime("%Y-%m-%d %H:%M:%S"), label, " ".join(cmd), cwd)
            )
            log.flush()
            opts = {
                "cwd": cwd,
                "env": env,
                "stdin": subprocess.DEVNULL,
                "stdout": log,
                "stderr": subprocess.STDOUT,
                "close_fds": True,
            }
            if _ON_WINDOWS:
                opts["creationflags"] = CREATE_NO_WINDOW
            else:
                opts["start_new_session"] = True
            try:
                proc = subprocess.Popen(cmd, **opts)
            except OSError as exc:
                self._note("avvio di %s fallito: %s" % (label, exc))
                return None
        if self._job is not None and not self._job.assign(proc):
            self._note(
                "ATTENZIONE: %s non e' entrato nel Job Object: se il launcher "
                "muore, il figlio resta vivo e tiene il lock" % label
            )
        self._note("%s avviato (pid %d)" % (label, proc.pid))
        return proc

    def _start_engine(self) -> None:
        if not os.access(ENGINE, os.X_OK):
            self._note("ATTENZIONE: motore assente o non eseguibile: %s" % ENGINE)
            return
        # Il motore non accetta un --root: la cwd *e'* la root dati, e i
        # percorsi relativi dei preset funzionano solo da li'.
        self.engine = self._spawn([ENGINE], os.environ.copy(), self.data, "motore")

    def request_engine(self) -> None:
        """Avvio on-demand del motore standalone (menu/bottone dell'app).

        Idempotente: se e' gia' vivo non fa nulla. La web UI lo vede appena
        la socket di controllo compare (il percorso fisso e' letto a ogni
        connessione), senza ritocchi alla pagina."""
        if self.engine is not None and self.engine.poll() is None:
            self._note("motore gia' in esecuzione")
            return
        if engine_running():
            self._note("motore gia' attivo (lock %s)" % ENGINE_LOCK)
            return
        self._note("avvio del motore standalone su richiesta")
        self._start_engine()

    def _web_command(self) -> list[str]:
        """Comando che avvia web/server.py.

        Su Linux/macOS e' un interprete di sistema piu' lo script. Su Windows
        non esiste un python di sistema e PyInstaller non ne produce uno: il
        front-end Windows lancia il proprio eseguibile con --web-server, che
        importa web/server.py in un processo figlio (stesso ruolo, stesso log,
        stessa vita legata al Job Object).
        """
        python = (SYSTEM_PYTHON if SYSTEM_PYTHON and os.access(SYSTEM_PYTHON, os.X_OK)
                  else sys.executable)
        return [python, WEB_SERVER]

    def _start_web(self) -> None:
        if not os.path.isfile(WEB_SERVER):
            self._note("ATTENZIONE: web server assente: %s" % WEB_SERVER)
            return
        env = os.environ.copy()
        # La porta va passata esplicitamente: il server ha un default suo
        # (8080) e deve ascoltare esattamente dove si collega la WebView.
        env["NAMZERO_WEB_PORT"] = str(self.port)
        # NAMZERO_ROOT sposta config/models/irs sulla root per-utente; gli
        # asset web restano nella directory del pacchetto.
        env["NAMZERO_ROOT"] = self.data
        # Senza questo il log della UI arriverebbe a blocchi da 4 KB: nella
        # pagina di errore si leggerebbe solo roba vecchia.
        env["PYTHONUNBUFFERED"] = "1"
        self.web = self._spawn(self._web_command(), env, APP_DIR, "web server")

    def _warn_engine_running(self) -> None:
        """Avviso non modale: il launcher non deve restare appeso.

        run() su questo dialogo aprirebbe un loop GTK annidato prima di
        Gtk.main(): un SIGTERM in quel momento resterebbe in coda e il web
        server gia' avviato diventerebbe orfano. show_all() mostra lo stesso
        messaggio e lascia il controllo al loop principale.
        """
        dialog = Gtk.MessageDialog(
            transient_for=self.window,
            modal=False,
            message_type=Gtk.MessageType.WARNING,
            buttons=Gtk.ButtonsType.OK,
            text="namzero-lite \u00e8 gi\u00e0 in esecuzione",
        )
        dialog.format_secondary_text(
            "Un altro motore tiene il lock %s, quindi non ne avvio un secondo.\n\n"
            "La finestra si collega alla web UI attiva; per fermare il motore "
            "usa \u00absudo systemctl stop namzero-lite\u00bb." % ENGINE_LOCK
        )
        self._warn_dialog = dialog
        dialog.show_all()

    # ── attesa della porta ────────────────────────────────────────────────

    def _log_tail(self, lines: int = 12) -> str:
        """Ultime righe del log: la pagina di errore mostra la causa vera."""
        try:
            with open(self.log_path, "r", encoding="utf-8", errors="replace") as fh:
                return "".join(fh.readlines()[-lines:]).strip()
        except OSError:
            return ""

    def _poll_ready(self) -> bool:
        if self._shutting_down:
            return SOURCE_REMOVE
        if (
            self.web is not None
            and self.web.poll() is not None
            and not port_is_open(self.port)
        ):
            # Uscito prima di ascoltare: aspettare i 10 s non aggiungerebbe
            # nulla, il log dice gia' perche'.
            self._show_error("il web server \u00e8 uscito subito dopo l'avvio")
            return SOURCE_REMOVE
        # Motore uscito: NON e' la modalita' offline (in quel caso il motore
        # resta vivo di proposito). Un motore morto rende la UI inutile, quindi
        # va detto subito invece di caricare una pagina di controlli che non
        # funzionano. Caso tipico: un modello .nam mancante nel preset attivo.
        if self.engine is not None and self.engine.poll() is not None:
            code = self.engine.returncode
            tail = self._log_tail()
            self._show_error(
                "il motore \u00e8 uscito con codice %s. La UI non pu\u00f2 \n"
                "funzionare senza di lui: i controlli resterebbero muti.\n\n"
                "Ultime righe del log:\n%s" % (code, tail)
            )
            return SOURCE_REMOVE
        if port_is_open(self.port):
            self._load_url(self.url)
            self._note("web UI pronta su %s" % self.url)
            return SOURCE_REMOVE
        if time.monotonic() >= self._wait_deadline:
            self._show_error(
                "la web UI non ha risposto entro %d s" % int(WAIT_TIMEOUT_S)
            )
            return SOURCE_REMOVE
        return SOURCE_CONTINUE

    def _show_error(self, detail: str) -> None:
        self._note("ERRORE: " + detail)
        engine_state = "non avviato (--no-engine)"
        if self.engine is not None:
            code = self.engine.poll()
            if code is None:
                engine_state = "in esecuzione (pid %d)" % self.engine.pid
            else:
                engine_state = (
                    "uscito con codice %s (possibile modalit\u00e0 offline: "
                    "controlla il device audio)" % code
                )
        self._load_html(
            error_html(
                self.port,
                self.log_path,
                detail,
                engine_state,
                self.web_external,
            )
        )

    # ── segnali e chiusura ────────────────────────────────────────────────

    def _install_signal_handlers(self) -> None:
        # Gtk.main() gira in C: un handler Python "normale" verrebbe eseguito
        # solo al prossimo bytecode Python, cioe' chissa' quando.
        # GLib.unix_signal_add aggancia il segnale al main loop, che gira
        # sempre, e il callback parte subito.
        for sig in (signal.SIGINT, signal.SIGTERM):
            GLib.unix_signal_add(GLib.PRIORITY_HIGH, sig, self._on_unix_signal)

    def _on_unix_signal(self) -> bool:
        self._note("segnale ricevuto: chiudo")
        self._close_window()  # destroy -> _begin_shutdown
        return SOURCE_CONTINUE

    def _on_destroy(self, *_args) -> None:
        self._begin_shutdown()

    def _begin_shutdown(self) -> None:
        if self._shutting_down:
            return
        self._shutting_down = True
        self._children = [p for p in (self.engine, self.web) if p is not None]
        for proc in self._children:
            if proc.poll() is None:
                try:
                    # POSIX: SIGTERM, il motore salva ed esce pulito. Windows:
                    # TerminateProcess, senza preavviso: lo stato che conta
                    # (.last_slot, preset) e' gia' su disco e il lock lo
                    # libera il kernel, quindi non si perde niente.
                    proc.terminate()
                except OSError:
                    pass
        self._shutdown_deadline = time.monotonic() + TERM_TIMEOUT_S
        if not self._children:
            self._release_job()
            self._quit_main_loop()
            return
        self._schedule(100, self._poll_shutdown)

    def _poll_shutdown(self) -> bool:
        alive = [p for p in self._children if p.poll() is None]
        if not alive:
            self._release_job()
            self._quit_main_loop()
            return SOURCE_REMOVE
        now = time.monotonic()
        if now < self._shutdown_deadline:
            return SOURCE_CONTINUE
        if not self._force_killed:
            # SIGTERM ignorato (o motore bloccato su un device audio che non
            # risponde): dopo 3 s si passa a SIGKILL, altrimenti il lock
            # /tmp resta preso e il prossimo avvio non parte.
            for proc in alive:
                try:
                    proc.kill()
                except OSError:
                    pass
            self._force_killed = True
            self._shutdown_deadline = now + KILL_TIMEOUT_S
            return SOURCE_CONTINUE
        # Nemmeno SIGKILL ha liberato i figli in tempo: non si resta appesi.
        # Su Windows chiudere il job termina comunque quello che e' rimasto.
        self._release_job()
        self._quit_main_loop()
        return SOURCE_REMOVE

    def _release_job(self) -> None:
        """Chiude il Job Object Windows: i figli rimasti vengono terminati.

        Si chiama solo quando non c'e' piu' niente da attendere, perche' con
        KILL_ON_JOB_CLOSE la chiusura dell'handle e' immediata e definitiva.
        Su POSIX _job e' None e non succede niente.
        """
        if self._job is not None:
            self._job.close()
            self._job = None

    def force_kill(self) -> None:
        """Uscita di emergenza (es. Ctrl-C durante l'avvio, loop non ancora su)."""
        for proc in (self.engine, self.web):
            if proc is not None and proc.poll() is None:
                try:
                    proc.kill()
                except OSError:
                    pass

    # ── log ───────────────────────────────────────────────────────────────

    def _note(self, text: str) -> None:
        line = "%s launcher: %s" % (time.strftime("%Y-%m-%d %H:%M:%S"), text)
        try:
            with open(self.log_path, "a", encoding="utf-8") as fh:
                fh.write(line + "\n")
        except OSError:
            pass
        if self.args.debug:
            print("[namzero-lite-gui] " + text, file=sys.stderr, flush=True)


# ── avvio ──────────────────────────────────────────────────────────────────


def parse_args(argv=None):
    parser = argparse.ArgumentParser(
        prog="namzero-lite-gui",
        description="Finestra desktop per namzero-lite (motore + web UI locale).",
    )
    parser.add_argument(
        "--no-engine",
        action="store_true",
        help="non avviare il motore: usa quello gia' attivo "
        "(es. il servizio systemd namzero-lite)",
    )
    parser.add_argument(
        "--engine",
        dest="auto_engine",
        action="store_true",
        help="avvia il motore standalone all'apertura (il default e' NON "
        "avviarlo: l'app e' la GUI dei plugin, e un motore locale ruba CPU "
        "al DAW; per suonare standalone si attiva da menu/bottone)",
    )
    parser.add_argument(
        "--debug",
        action="store_true",
        help="log dettagliato su stderr e console WebKit abilitata",
    )
    parser.add_argument(
        "--port",
        type=int,
        default=None,
        metavar="N",
        help="porta preferita della web UI (default 8080, poi la prima "
        "libera fra le successive)",
    )
    return parser.parse_args(argv)


def root_refusal() -> str:
    """Messaggio di rifiuto se stiamo girando come root, altrimenti "".

    La GUI non deve funzionare da root: e' un'applicazione utente e da root
    cambiano tre cose, tutte sbagliate.

    1. HOME e' /root, quindi config_dir() crea /root/.config/namzero (una
       copia nuova dalla factory, con device "hw:XTONE"): il motore apre un
       device diverso da quello configurato e, se non c'e', resta in
       modalita' offline. Finestra normale, nessun suono.
    2. l'ambiente XDG di root non porta al bus di sessione: nemmeno un device
       "default" (PulseAudio/PipeWire) e' raggiungibile.
    3. si scrivono file di proprieta' di root nella home sbagliata, e gli
       avvisi at-spi/dconf (/root/.cache/at-spi/bus_0) sporcano il log.

    Non c'e' un override: non e' un caso limite da aggirare, e' un uso
    sbagliato. Per farla partire senza login esiste la modalita' servizio
    (systemd), che ha un utente di servizio dedicato.
    """
    # Su Windows non esiste root e os.geteuid non c'e': l'installazione e'
    # per-utente e chi lancia l'app e' gia' l'utente giusto. Su POSIX il
    # comportamento e' quello di sempre.
    if _ON_WINDOWS or os.geteuid() != 0:
        return ""
    hint = ""
    user = os.environ.get("SUDO_USER", "").strip()
    if user and user != "root":
        # Caso piu' comune: `sudo namzero-lite-gui`. Dire come togliere il sudo
        # evita che il messaggio sembri un vicolo cieco.
        hint = ("\n\nTogli il sudo: e' sufficiente\n  namzero-lite-gui\n"
                "oppure aprila dal menu applicazioni.")
    return (
        "non va avviata come root." + hint + "\n\n"
        "Da root la configurazione finisce in /root (una copia nuova, con il "
        "device di default) e l'audio della tua sessione non e' raggiungibile: "
        "la finestra si aprirebbe ma non si sentirebbe nulla.\n\n"
        "Non serve sudo: le capability realtime sono gia' sul binario, "
        "applicate dal pacchetto. Se ti serve che parta senza login, usa la "
        "modalita' servizio (systemd), che gira con l'utente dedicato namzero."
    )


def main(argv=None) -> int:
    args = parse_args(argv)
    # Il rifiuto di root e' gia' avvenuto a livello di modulo, prima di importare
    # GTK: qui si arriva solo come utente normale.

    # prgname prima della finestra: da qui GTK ricava il WM_CLASS, che deve
    # combaciare con StartupWMClass del file .desktop e col nome dell'icona.
    require_gtk()
    GLib.set_prgname("namzero-lite")
    GLib.set_application_name("namzero-lite")

    # Tema scuro per i controlli nativi. I <select> della UI sono widget GTK,
    # non HTML: il popup lo disegna GTK con il tema di sistema, ignorando il
    # CSS della pagina. Con un tema chiaro il popup veniva chiaro mentre il
    # testo restava bianco (CSS), cioe' illeggibile. Questa preferenza fa
    # usare a GTK la variante scura anche per quei widget. E' la seconda
    # linea di difesa: la prima e' color-scheme:dark nel CSS delle pagine.
    try:
        settings = Gtk.Settings.get_default()
        if settings is not None:
            settings.set_property("gtk-application-prefer-dark-theme", True)
    except (TypeError, AttributeError) as exc:  # pragma: no cover - dipende dal tema
        print("namzero-lite-gui: tema scuro non applicato (%s)" % exc, file=sys.stderr)

    try:
        launcher = Launcher(args)
    except ValueError as exc:
        print("namzero-lite-gui: %s" % exc, file=sys.stderr)
        return 2
    try:
        launcher.run()
    except KeyboardInterrupt:
        # Arriva solo se il segnale non e' passato da GLib (avvio iniziale).
        launcher.force_kill()
        return 130
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
