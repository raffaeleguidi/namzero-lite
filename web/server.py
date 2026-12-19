#!/usr/bin/env python3
"""Servizio web locale per namzero-lite (nessuna dipendenza esterna).

Serve la pagina, inoltra comandi/stato al socket di controllo del motore,
gestisce file, reti WiFi conosciute e l'import da TONE3000.
"""
import base64
import hashlib
import http.server
import ipaddress
import json
import os
import re
import secrets
import select
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

# APP e' dove vivono programma e asset web (nel pacchetto /opt/namzero-lite);
# ROOT e' la radice dei *dati* (config, models, irs). In modalita' servizio
# coincidono; in modalita' desktop il launcher passa NAMZERO_ROOT puntando alla
# cartella per-utente, cosi' preset e modelli non richiedono permessi di
# sistema. Gli asset statici devono restare presi da APP: un utente non ha
# perche' avere una copia di web/ nella propria home.
APP = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.environ.get("NAMZERO_ROOT") or APP
WEB = os.path.join(APP, "web")
_IS_WIN = sys.platform == "win32"
_IS_MAC = sys.platform == "darwin"


def _default_ctl_path():
    """Percorso del canale di controllo, identico a quello di src/main.cpp.

    Su POSIX e' una socket AF_UNIX. Su Windows e' un **file-porta**: il motore
    ascolta su TCP 127.0.0.1 con porta effimera e scrive il numero in questo
    file (vedi ControlSocket::listen_loopback).

    Su POSIX il nome e' per-utente perche' in /tmp c'e' lo sticky bit: un
    residuo di un'altra esecuzione di un ALTRO utente (tipico: la GUI lanciata
    una volta con sudo) non e' cancellabile e il motore non riusciva a fare il
    bind.

    Su Windows /tmp non esiste: il motore usa %TEMP% e un nome per-utente
    (main.cpp, ramo _WIN32), con gli stessi caratteri sostituiti. Il nome deve
    combaciare carattere per carattere, altrimenti la UI non trova il motore e
    sembra spento.

    Perche' TCP e non AF_UNIX, che Windows 10 1803+ ha davvero: il sistema ce
    l'ha, il Python no. CPython compila _socket con _WIN32_WINNT = Windows 8
    (PC/pyconfig.h, Py_WINVER), quindi socket.AF_UNIX non esiste in nessuna
    build ufficiale per Windows, a nessuna versione. Il messaggio "serve
    Windows 10 1803+" che si leggeva prima era fuorviante: dipendeva dalla
    build di Python, non dal sistema.
    """
    if _IS_WIN:
        import tempfile
        user = os.environ.get("USERNAME") or "utente"
        # Stessa sostituzione del motore (src/main.cpp, ramo _WIN32): solo
        # backslash, slash, due punti e spazio. Deve combaciare carattere per
        # carattere, comprese le regole di sostituzione, o la UI cerca un file
        # che il motore non ha scritto.
        user = "".join("_" if ch in "\\/:" or ch == " " else ch for ch in user)
        return os.path.join(tempfile.gettempdir(),
                            "namzero-lite-ctl-%s.port" % user)
    return "/tmp/namzero-lite-ctl.%d.sock" % os.getuid()


CTL = os.environ.get("NAMZERO_CTL_SOCKET") or _default_ctl_path()

# Istanza plugin bersaglio: iid "pid-N", pid intero (legacy, univoco solo se
# il pid ha una istanza sola), "last" (l'editor aperto piu' di recente) o None
# (default: "last", e senza istanze collegate il percorso fisso storico). La
# sceglie ?instance=... su ogni richiesta HTTP (Handler._pick_instance).
_INSTANCE_PID = None
# ── server GUI: la porta fissa dove le istanze plugin si agganciano ─────────
# Convenzione senza variabili d'ambiente (src/engine/gui_client.h): chi ha una
# GUI da servire (questo server o l'app desktop) sta in listen su
# 127.0.0.1:51717 e la tiene aperta; il plugin e' SEMPRE client — funziona
# anche dentro un host sandboxato (GarageBand), dove il listener non e'
# possibile (connessioni rifiutate dall'esterno, provato il 2026-12-17).
# Sulla stessa connessione passano lo stato (client -> server) e i comandi
# (server -> client): il "registro" e' la tabella delle connessioni vive.
# Nessun file, nessun pid da spazzare: quando la connessione cade l'istanza
# non c'e' piu'.

GUI_PORT = 51717  # kGuiPort in src/engine/gui_client.h: parte del contratto
# Override SOLO per test/CI (piu' manager sulla stessa macchina): in
# produzione la porta e' fissa per convenzione.
GUI_PORT = int(os.environ.get("NAMZERO_GUI_PORT") or GUI_PORT)


class _PluginCtx:
    """Una istanza plugin collegata: connessione, ultimo stato, versione."""

    def __init__(self, conn, f, w):
        self.conn = conn
        self.f = f  # lettura: hello e spinte di stato
        self.w = w  # scrittura: i comandi della web UI
        self.iid = ""  # identita' stabile "pid-N" (piu' istanze per processo)
        self.pid = 0
        self.kind = "plugin"
        self.label = ""
        self.last_state = None
        self.ver = 0
        self.cond = threading.Condition()
        # Un comando alla volta per istanza: il send + attesa stato non vanno
        # intrecciati fra due richieste HTTP, altrimenti la seconda legge lo
        # stato del primo.
        self.op_lock = threading.Lock()


_PLUGINS = {}
_PLUGINS_LOCK = threading.Lock()

# L'istanza agganciata piu' di recente (hello piu' recente vince). E' il
# bersaglio di default della UI: con piu' istanze, l'utente lavora su quella
# con l'editor aperto per ultimo — la scelta esplicita resta ?instance=<iid>.
_LAST_OPENED = [None]  # iid; in lista per poterlo cambiare senza global


def _last_opened():
    with _PLUGINS_LOCK:
        return _LAST_OPENED[0]


def _plugin_ctx(key):
    """Ricerca dell'istanza per chiave. key puo' essere:
    - "last": l'istanza agganciata piu' di recente (None se non ce ne sono);
    - un iid "pid-N" (il modo corretto, unico per istanza);
    - un pid intero (legacy): va bene finche' sul pid c'e' una istanza sola,
      altrimenti e' ambiguo e lo si dice (la UI deve usare l'iid)."""
    with _PLUGINS_LOCK:
        if key == "last":
            last = _LAST_OPENED[0]
            return _PLUGINS.get(last) if last else None
        if isinstance(key, str) and not key.isdigit():
            return _PLUGINS.get(key)
        pid = int(key)
        hits = [c for c in _PLUGINS.values() if c.pid == pid]
        if len(hits) == 1:
            return hits[0]
        if len(hits) > 1:
            raise LookupError("pid %d ha %d istanze collegate: usa "
                              "?instance=<iid> (elenco su /api/instances)"
                              % (pid, len(hits)))
        return None


def _manager_reader(conn):
    """Legge una connessione plugin: hello, poi spinte di stato. Alla caduta
    l'istanza esce dalla tabella (il client si riconnette da solo)."""
    conn.settimeout(None)
    f = conn.makefile("rb")
    w = conn.makefile("wb")
    ctx = _PluginCtx(conn, f, w)
    try:
        for raw in f:
            line = raw.decode("utf-8", "replace").strip()
            if not line:
                continue
            try:
                obj = json.loads(line)
            except ValueError:
                continue
            op = obj.get("op")
            if op == "hello":
                pid = obj.get("pid")
                if not isinstance(pid, int) or pid <= 0:
                    continue
                iid = obj.get("iid")
                # Client senza iid (binario piu' vecchio del manager): il pid
                # fa da chiave, con la sola limitazione di una istanza per
                # processo che il vecchio comportamento aveva comunque.
                if not isinstance(iid, str) or not iid:
                    iid = str(pid)
                ctx.iid = iid
                ctx.pid = pid
                ctx.kind = str(obj.get("kind", "plugin"))
                ctx.label = str(obj.get("label", ""))
                with _PLUGINS_LOCK:
                    old = _PLUGINS.get(iid)
                    _PLUGINS[iid] = ctx
                    _LAST_OPENED[0] = iid  # l'ultimo hello: bersaglio default
                # Riconnessione della stessa istanza: la connessione vecchia
                # (mezza morta) si chiude, cosi' il suo reader la ritira.
                if old is not None and old is not ctx:
                    try:
                        old.conn.close()
                    except OSError:
                        pass
                continue
            if op == "state" and ctx.pid:
                st = obj.get("state")
                if isinstance(st, dict):
                    with ctx.cond:
                        ctx.last_state = st
                        ctx.ver += 1
                        ctx.cond.notify_all()
                continue
            # op sconosciute: ignorate (compatibilita' in avanti)
    except OSError:
        pass
    finally:
        try:
            conn.close()
        except OSError:
            pass
        with _PLUGINS_LOCK:
            if ctx.iid and _PLUGINS.get(ctx.iid) is ctx:
                del _PLUGINS[ctx.iid]
                # La scomparsa del bersaglio default toglie il nome: la
                # selezione esplicita (?instance=<iid>) resta com'e'.
                if _LAST_OPENED[0] == ctx.iid:
                    _LAST_OPENED[0] = None


def _manager_accept(sock):
    while True:
        try:
            conn, _addr = sock.accept()
        except OSError:
            return  # listener chiuso (shutdown del processo)
        threading.Thread(target=_manager_reader, args=(conn,),
                         daemon=True).start()


def _start_gui_manager():
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        sock.bind(("127.0.0.1", GUI_PORT))
    except OSError as exc:
        # Gia' presa: o un nostro server GUI in corsa (a cui le istanze si
        # agganciano) o un'app estranea. Questo processo resta senza registro,
        # ma lo dice invece di sedersi sopra un altro server.
        print("server GUI: porta %d non disponibile (%s): questo processo "
              "non ospita il registro plugin" % (GUI_PORT, exc), flush=True)
        return
    sock.listen(16)
    print("server GUI: in ascolto su 127.0.0.1:%d (istanze plugin)"
          % GUI_PORT, flush=True)
    threading.Thread(target=_manager_accept, args=(sock,), daemon=True).start()


def _target_instance():
    """Bersaglio plugin per questa richiesta, o None per il percorso fisso
    (device/standalone). ?instance=last e' il default della UI: quando non
    c'e' nessun plugin collegato ricade sul motore fisso, altrimenti la
    pagina dello standalone direbbe 'istanza last non collegata'."""
    key = _INSTANCE_PID
    if key is None:
        return None
    if key == "last":
        try:
            return key if _plugin_ctx("last") is not None else None
        except LookupError:
            return None
    return key


def _plugin_once(key, payload):
    try:
        ctx = _plugin_ctx(key)
    except LookupError as exc:
        raise OSError(str(exc))
    if ctx is None:
        raise OSError("istanza %s non collegata al server GUI (apri la "
                      "finestra del plugin; elenco su /api/instances)"
                      % (key,))
    with ctx.op_lock:
        # payload None = "manda lo stato": per il client e' un comando vero,
        # non la riga "null" (che il dispatcher scarterebbe).
        cmd = payload if payload is not None else {"cmd": "state"}
        ctx.w.write((json.dumps(cmd) + "\n").encode())
        ctx.w.flush()
        with ctx.cond:
            v0 = ctx.ver
            ctx.cond.wait(2.5)
        if ctx.last_state is None:
            raise OSError("istanza %d collegata ma senza stato" % pid)
        return ctx.last_state


def _ctl_endpoint():
    """(family, address) del canale di controllo.

    Su Windows si legge il file-porta a ogni connessione: il numero cambia a
    ogni avvio e a ogni re-exec del motore (cambio preset, Applica audio), quindi
    non si puo' leggere una volta sola all'import.

    Su POSIX resta AF_UNIX. NAMZERO_CTL_PORT_FILE, impostata esplicitamente,
    forza lo stesso percorso TCP anche qui: serve ai test, che cosi' collaudano
    il ramo Windows senza Windows.

    """
    port_file = os.environ.get("NAMZERO_CTL_PORT_FILE")
    if _IS_WIN or port_file:
        path = port_file or CTL
        try:
            with open(path, encoding="ascii") as f:
                raw = f.read().strip()
            port = int(raw)
        except FileNotFoundError:
            raise OSError("motore non in ascolto: manca il file-porta %s" % path)
        except (OSError, ValueError) as exc:
            raise OSError("file-porta %s illeggibile: %s" % (path, exc))
        if not 0 < port < 65536:
            raise OSError("file-porta %s: porta %r non valida" % (path, raw))
        return socket.AF_INET, ("127.0.0.1", port)

    if not hasattr(socket, "AF_UNIX"):
        raise OSError("AF_UNIX non disponibile in questo Python e nessun "
                      "NAMZERO_CTL_PORT_FILE impostato: il motore non e' "
                      "comandabile")
    return socket.AF_UNIX, CTL


def _ctl_open(timeout=2.5):
    """Socket gia' connessa al motore, con la famiglia giusta per il sistema."""
    family, addr = _ctl_endpoint()
    s = socket.socket(family, socket.SOCK_STREAM)
    try:
        s.settimeout(timeout)
        s.connect(addr)
    except OSError:
        s.close()
        raise
    return s
# Config viva delle opzioni globali (slot, gate, eq, tuner, audio). L'override
# da ambiente serve solo ai test: in produzione resta config/presets.json.
PRESETS_CFG = (os.environ.get("NAMZERO_PRESETS_CONFIG")
               or os.path.join(ROOT, "config/presets.json"))
# Preset dei singoli slot: un file JSON per preset. Servono a scaricare/caricare
# un preset fra due macchine (es. Mac -> Raspberry Pi).
PRESET_DIR = os.path.join(ROOT, "config/presets")
# Override solo per test: la config viva resta config/wifi.json.
WIFI = os.environ.get("NAMZERO_WIFI_CONFIG") or os.path.join(ROOT, "config/wifi.json")
WIFI_AP_DEFAULT = {"enabled": True, "ssid": "namzero-lite",
                   "password": "namzero-lite"}
WIFI_AP_CON = "namzero-lite-ap"
# Override solo per test: punta a un server TONE3000 simulato cosi' i test
# possono esercitare il flusso OAuth senza rete e senza un client_id vero.
T3K_API = os.environ.get("NAMZERO_T3K_API") or "https://www.tone3000.com"
T3K_CFG = os.path.join(ROOT, "config/tone3000.json")
PORT = int(os.environ.get("NAMZERO_WEB_PORT", "8080"))
_pending = {}  # state -> {verifier, redirect_uri}


def _lan_ip():
    """IP dell'interfaccia usata per uscire, non il 127.0.1.1 dell'hostname."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("8.8.8.8", 80))
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


# ── motore ──────────────────────────────────────────────────────────────────

# Comandi idempotenti: se il re-exec chiude la connessione a meta' richiesta si
# possono ripetere senza applicarli due volte (looper e rename restano fuori).
_RETRYABLE = {"state", "slot", "reload", "param", "set", "file", "save",
              "save_options", "defaults", "boost", "autoengage", "eq", "tuner"}


def _ctl_once(payload):
    target = _target_instance()
    if target is not None:
        return _plugin_once(target, payload)
    s = _ctl_open()
    try:
        f = s.makefile("rwb")
        if payload is not None:
            f.write((json.dumps(payload) + "\n").encode())
            f.flush()
            if payload.get("cmd") == "looper":
                # il looper applica il comando nel thread audio al blocco dopo:
                # si aspetta un attimo prima di leggere lo stato.
                time.sleep(0.09)
            if (payload.get("cmd") == "set" and payload.get("slot") == "mod"
                    and "position" in payload):
                # Il cambio posizione del mod salva il preset e fa re-exec del
                # motore (~300 ms): la connessione cade. Si riapre e si legge
                # lo stato nuovo, invece di restituire un errore alla UI.
                s.close()
                time.sleep(0.7)
                return ctl(None)
        f.write(b'{"cmd":"state"}\n')
        f.flush()
        line = f.readline()
        # L'engine manda anche gli snapshot in broadcast: il primo messaggio
        # puo' essere quello precedente al comando. Si legge l'ultimo
        # disponibile in una finestra breve e si chiude subito (il motore
        # accetta piu' client, ma la connessione non va tenuta aperta).
        s.settimeout(0.03)
        try:
            while True:
                nxt = f.readline()
                if not nxt:
                    break
                line = nxt
        except (socket.timeout, OSError):
            pass
        if not line:
            raise RuntimeError("motore senza risposta")
        return json.loads(line)
    finally:
        s.close()


def ctl(payload):
    # Istanza plugin non collegata = risposta definitiva, non un momento di
    # transizione: si esce subito invece di consumare la finestra di retry
    # (che e' pensata per il re-exec del motore fisso).
    target = _target_instance()
    if target is not None:
        try:
            missing = _plugin_ctx(target) is None
        except LookupError as exc:
            raise OSError(str(exc))
        if missing:
            raise OSError("istanza %s non collegata al server GUI (apri la "
                          "finestra del plugin)" % target)
    # Il cambio preset rilancia il motore (~300-500 ms): la socket sparisce e
    # ricompare, e la connessione puo' cadere anche dopo il connect se l'exec
    # avviene nel mezzo. Si ripete per ~4 s invece di rispondere 503: la UI
    # non deve mostrare "disconnesso" durante un cambio preset.
    retryable = payload is None or payload.get("cmd") in _RETRYABLE
    deadline = time.time() + 4.0
    while True:
        try:
            return _ctl_once(payload)
        except Exception:
            if not retryable or time.time() >= deadline:
                raise
            time.sleep(0.1)


# ── TONE3000 ────────────────────────────────────────────────────────────────

def t3k_cfg():
    try:
        with open(T3K_CFG) as f:
            return json.load(f)
    except Exception:
        return {"client_id": "", "tokens": None}


def app_version():
    """Versione del pacchetto, da APP/VERSION (o "" se manca).

    Letta dal file e non scritta nel codice: la stessa sorgente che usa il
    launcher per il titolo della finestra, cosi' le due non possono divergere.
    Su un checkout git senza installazione il file c'e' comunque (e' in repo),
    su un pacchetto lo scrive build-deb.sh.
    """
    for name in ("VERSION", "version"):
        try:
            with open(os.path.join(APP, name)) as f:
                v = f.read().strip().lstrip("v")
                if v:
                    return v
        except OSError:
            continue
    return ""


def detect_mode():
    """Modalita' di installazione: "desktop" o "service".

    La scrive il postinst in /var/lib/namzero/install-mode. Serve alla UI per
    nascondere cio' che non ha senso in desktop (il pannello WiFi: su un
    laptop non c'e' un access point da gestire). In assenza del file si assume
    "service": e' il comportamento storico, e non nascondere nulla e' l'errore
    meno dannoso.
    """
    # Ne' macOS ne' Windows hanno un'installazione "servizio": niente systemd,
    # niente access point. Il pannello WiFi della UI non ha senso e va
    # nascosto. Su Windows il launcher e' l'unico modo previsto di avviare
    # l'app (niente servizio, per scelta di WIN_PLAN.md).
    if _IS_MAC or _IS_WIN:
        return "desktop"
    try:
        with open("/var/lib/namzero/install-mode") as f:
            mode = f.read().strip()
    except OSError:
        return "service"
    return mode if mode in ("desktop", "service") else "service"


def t3k_redirect_uri(host_header, cfg=None):
    """URI di callback OAuth, con override esplicito se configurato.

    TONE3000 valida il redirect_uri contro quello registrato sull'app: deve
    combaciare al carattere. Dedurre l'host dalla richiesta non basta, perche'
    la WebView puo' caricare 127.0.0.1 mentre l'app e' registrata su
    localhost (o viceversa), e l'utente vede un errore di redirect.

    Precedenza: NAMZERO_T3K_REDIRECT -> tone3000.json:redirect_uri -> host
    della richiesta (con fallback all'IP LAN se l'host non e' utilizzabile).
    """
    if cfg is None:
        cfg = t3k_cfg()
    override = (os.environ.get("NAMZERO_T3K_REDIRECT", "").strip()
                or str(cfg.get("redirect_uri") or "").strip())
    if override:
        return override

    host, _, port = (host_header or "").partition(":")
    port = port or "80"
    h = host.strip("[]").lower()
    ok = h in ("localhost", "127.0.0.1", "::1") or h.endswith(".local")
    if not ok:
        try:
            ok = ipaddress.ip_address(h).version == 4
        except ValueError:
            ok = False
    if not ok:
        # TONE3000 accetta http solo per IP letterale/.local: se l'utente
        # ha aperto il Pi per nome, si usa l'IP risolto.
        h = _lan_ip()
    return "http://%s:%s/t3k/callback" % (h, port)


# Valore di esempio del repo: NON e' un client_id valido. Se lo si manda a
# TONE3000 la risposta e' "invalid_client / Unknown client_id", che l'utente
# vede come pagina di errore dopo aver cliccato "Scegli ampli" senza capire
# che il problema e' nel proprio file di configurazione.
T3K_PLACEHOLDER = "SOSTITUISCI"


def t3k_client_problem(cfg):
    """Problema con il client_id, oppure "" se sembra valido.

    Non si puo' validare davvero senza chiamare TONE3000 (il client_id ha un
    formato pubblico, non e' un segreto): qui si intercettano i casi che
    falliscono sempre, per dare un messaggio utile al posto dell'errore HTTP.
    """
    cid = str((cfg or {}).get("client_id") or "").strip()
    if not cid:
        return "client_id mancante: registra un'app su TONE3000 e incollalo qui"
    if T3K_PLACEHOLDER.lower() in cid.lower():
        return ("client_id ancora quello di esempio (%s): registra un'app su "
                "TONE3000 e incolla il tuo" % cid)
    if not cid.startswith("t3k_"):
        return ("client_id sospetto: atteso un valore che inizia con \"t3k_\", "
                "trovato \"%s\"" % cid[:24])
    return ""


def t3k_save(cfg):
    with open(T3K_CFG, "w") as f:
        json.dump(cfg, f, indent=2)
    os.chmod(T3K_CFG, 0o600)


def _b64u(raw):
    return base64.urlsafe_b64encode(raw).rstrip(b"=").decode()


def _http(method, url, data=None, headers=None, timeout=60):
    # Cloudflare di TONE3000 blocca lo User-Agent di urllib sui download
    # (403 error 1010): si presenta come browser.
    hdrs = {"User-Agent": "Mozilla/5.0 (X11; Linux aarch64) namzero-lite"}
    hdrs.update(headers or {})
    req = urllib.request.Request(url, data=data, headers=hdrs, method=method)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.status, r.read(), dict(r.headers)


# Serializza il refresh. I token endpoint ruotano il refresh_token: due
# richieste simultanee (UI + SSE, o due schede) farebbero fallire la seconda
# con invalid_grant, e si perderebbe la sessione per una gara.
_t3k_refresh_lock = threading.Lock()


def t3k_drop_tokens(motivo=""):
    """Cancella i token: la UI torna "non collegato" e richiede il login."""
    cfg = t3k_cfg()
    if cfg.get("tokens"):
        cfg["tokens"] = None
        try:
            t3k_save(cfg)
        except OSError:
            pass


def t3k_token():
    """Access token valido, rinnovandolo se serve. None se non c'e' sessione.

    La sessione vive in config/tone3000.json e sopravvive ai riavvii: si
    rinnova da sola finche' il refresh token e' valido. Se il rinnovo viene
    rifiutato (refresh scaduto/revocato) i token vengono cancellati, cosi' la
    UI chiede di nuovo il codice invece di fallire a ogni richiesta.
    """
    cfg = t3k_cfg()
    toks = cfg.get("tokens") or {}
    if not toks or not cfg.get("client_id"):
        return None
    # Margine di 60 s: un token che scade mentre la richiesta e' in volo
    # produrrebbe un 401 inutile.
    if time.time() <= float(toks.get("expires_at", 0)) - 60:
        return toks.get("access_token")

    with _t3k_refresh_lock:
        # Un'altra richiesta puo' aver gia' rinnovato mentre aspettavamo.
        cfg = t3k_cfg()
        toks = cfg.get("tokens") or {}
        if not toks:
            return None
        if time.time() <= float(toks.get("expires_at", 0)) - 60:
            return toks.get("access_token")

        rt = str(toks.get("refresh_token") or "")
        if not rt:
            t3k_drop_tokens("nessun refresh token")
            return None
        body = urllib.parse.urlencode({
            "grant_type": "refresh_token",
            "refresh_token": rt,
            "client_id": cfg["client_id"],
        }).encode()
        try:
            _, raw, _ = _http("POST", T3K_API + "/api/v1/oauth/token", body,
                              {"Content-Type": "application/x-www-form-urlencoded"})
            d = json.loads(raw)
            if not d.get("access_token"):
                raise ValueError("risposta senza access_token")
        except urllib.error.HTTPError as exc:
            # 400 invalid_grant = refresh scaduto o revocato: la sessione e'
            # finita, va rifatto il login. Un 5xx invece e' un guasto
            # temporaneo di TONE3000: i token restano, si riprova dopo.
            try:
                payload = json.loads(exc.read().decode("utf-8", "replace"))
            except Exception:
                payload = {}
            if exc.code in (400, 401) and payload.get("error") in (
                    "invalid_grant", "invalid_client", "invalid_request"):
                t3k_drop_tokens("refresh rifiutato: %s" % payload.get("error"))
            return None
        except Exception:
            return None

        toks = {"access_token": d["access_token"],
                # Se il server non ruota il refresh token, si tiene quello che
                # abbiamo: sovrascriverlo con "" perderebbe la sessione.
                "refresh_token": d.get("refresh_token") or rt,
                "expires_at": time.time() + float(d.get("expires_in", 3600))}
        cfg["tokens"] = toks
        try:
            t3k_save(cfg)
        except OSError:
            pass
        return toks["access_token"]


def t3k_get(path, raw=False):
    tok = t3k_token()
    if not tok:
        raise RuntimeError("TONE3000 non connesso")
    _, body, _ = _http("GET", T3K_API + path, headers={"Authorization": "Bearer " + tok})
    return body if raw else json.loads(body)


def presets_list():
    """Elenco dei preset configurati: [{"slot":0,"name":"vox_clean"}, ...].

    Legge la config viva (config/presets.json) e ricava il nome dal path
    "presets/<nome>.json". Gli slot vuoti/null vengono saltati.
    """
    with open(PRESETS_CFG) as f:
        cfg = json.load(f)
    out = []
    for slot, entry in enumerate(cfg.get("slots", [])):
        if not isinstance(entry, str) or not entry:
            continue
        name = os.path.basename(entry)
        if name.endswith(".json"):
            name = name[:-5]
        if name:
            out.append({"slot": slot, "name": name})
    return out


def _backup_file(path):
    """Copia path in path.bak, senza mai far fallire il chiamante.

    Tre trappole viste sul campo:
      - shutil.copy2 applica anche i metadati (chmod/chown): su un .bak
        rimasto di root, chmod fallisce con EPERM e il salvataggio intero
        andava perso per un backup che e' solo una comodita';
      - un .bak esistente di un altro utente non si sovrascrive;
      - su un filesystem pieno la copia fallisce.
    Il backup serve a poter tornare indietro, non a garantire l'operazione:
    se non riesce si prosegue e lo si dice nel log.
    """
    bak = path + ".bak"
    try:
        # Rimuovere prima evita di dover modificare un file altrui.
        if os.path.exists(bak):
            try:
                os.unlink(bak)
            except OSError:
                pass
        shutil.copyfile(path, bak)          # solo contenuto, niente metadati
        return True
    except OSError as exc:
        print("backup non riuscito per %s: %s" % (path, exc))
        return False


def _read_slots():
    """Lista grezza degli slot (stringhe, anche vuote) da presets.json."""
    raw = _read_presets()
    slots = raw.get("slots")
    if not isinstance(slots, list):
        return []
    return [s if isinstance(s, str) else "" for s in slots]


def _write_slots(slots, start_slot=None):
    """Scrive la lista degli slot, in modo atomico e con backup.

    Il motore rilegge presets.json solo all'avvio, quindi dopo una modifica
    strutturale serve un reload (lo fa il chiamante): senza, la tabella degli
    slot resta quella vecchia in memoria.
    """
    raw = _read_presets()
    raw["slots"] = list(slots)
    if start_slot is not None:
        raw["start_slot"] = start_slot
    tmp = PRESETS_CFG + ".tmp"
    try:
        if os.path.exists(PRESETS_CFG):
            _backup_file(PRESETS_CFG)
            mode = os.stat(PRESETS_CFG).st_mode & 0o777
        else:
            mode = 0o644
        with open(tmp, "w") as f:
            json.dump(raw, f, indent=2)
            f.write("\n")
        os.chmod(tmp, mode)
        os.replace(tmp, PRESETS_CFG)
    finally:
        if os.path.exists(tmp):
            try:
                os.unlink(tmp)
            except OSError:
                pass


def _preset_slug(raw):
    """Nome file da un nome scelto dall'utente: [A-Za-z0-9_-], niente altro.

    Stessa regola del rename lato motore, cosi' il nome mostrato in UI e il
    file coincidono sempre.
    """
    out = []
    for ch in str(raw or "").strip():
        if ch.isalnum() and ord(ch) < 128:
            out.append(ch)
        elif ch in "-_":
            out.append(ch)
        elif ch in " \t":
            out.append("_")
    return "".join(out).strip("_-")


def _preset_file(name):
    return os.path.join(PRESET_DIR, name + ".json")


def _unique_name(base):
    """base, base_2, base_3... primo nome libero."""
    name, i = base, 2
    while os.path.exists(_preset_file(name)):
        name = "%s_%d" % (base, i)
        i += 1
    return name


def _slot_of_name(name):
    for i, entry in enumerate(_read_slots()):
        if entry and os.path.basename(entry) == name + ".json":
            return i
    return None


def _active_slot():
    """Slot che il motore sta suonando, o None se non risponde."""
    try:
        st = ctl(None) or {}
        v = st.get("slot")
        return v if isinstance(v, int) else None
    except Exception:
        return None


def _state_or_empty():
    try:
        return ctl(None) or {}
    except Exception:
        return {}


def _boot_id(state=None):
    """Identificativo del processo motore (cambia a ogni re-exec)."""
    st = _state_or_empty() if state is None else state
    return (st.get("audio") or {}).get("boot_id")


def _wait_new_process(prev_boot, timeout=8.0):
    """Aspetta che risponda un processo DIVERSO da quello di prima.

    Il reload fa re-exec: per ~300 ms il vecchio motore e' ancora in piedi e
    accetta comandi. Una richiesta mandata in quella finestra viene eseguita
    dal processo vecchio, che ha in memoria la lista degli slot PRIMA della
    modifica (il re-exec costruisce `-p` da quella lista). Il risultato e' un
    motore che suona il file sbagliato pur riportando l'indice giusto.
    """
    fine = time.time() + timeout
    while time.time() < fine:
        st = _state_or_empty()
        b = _boot_id(st)
        if b is not None and b != prev_boot:
            return True
        time.sleep(0.05)
    return False


def _goto_slot(index, expected_entry=None, tentativi=3):
    """Porta il motore su `index` e verifica il FILE che sta suonando.

    `expected_entry` e' la voce della lista (es. "presets/x.json"): si
    controlla il nome del file nello stato, non solo l'indice, perche' un
    indice giusto con il file sbagliato e' esattamente il guasto che si vuole
    escludere. Si ritenta: se il primo comando e' arrivato al processo
    vecchio, il secondo arriva a quello nuovo.
    """
    atteso = os.path.basename(expected_entry) if expected_entry else None
    for _ in range(max(1, tentativi)):
        try:
            ctl({"cmd": "slot", "n": index})
        except Exception:
            return False
        if atteso is None:
            return True
        # Il re-exec dura ~300 ms: si aspetta che il nuovo processo risponda
        # e si guarda che file ha in mano.
        fine = time.time() + 3.0
        while time.time() < fine:
            st = _state_or_empty()
            suonato = os.path.basename(str(st.get("preset") or ""))
            if st.get("slot") == index and suonato == atteso:
                return True
            time.sleep(0.05)
    return False


def _follow_active(old_entry, new_slots, prev_boot=None):
    """Rimette il motore sul preset che stava suonando dopo un riordino.

    Il motore tiene l'indice, non il file: dopo uno spostamento o una
    cancellazione lo stesso indice puo' puntare a un altro preset, e l'utente
    si ritroverebbe a sentire qualcosa che non ha scelto. Si cerca il file che
    era attivo nella lista nuova e gli si dice di andare li'.

    Se il file non c'e' piu' (e' stato cancellato) si resta sull'indice
    limitato all'elenco: e' comunque uno slot valido.
    """
    if not old_entry:
        return
    idx = None
    for i, entry in enumerate(new_slots):
        if entry == old_entry:
            idx = i
            break
    if idx is None:
        a = _active_slot()
        if a is None:
            return
        idx = max(0, min(a, len(new_slots) - 1))
    if prev_boot is not None:
        _wait_new_process(prev_boot)
    _goto_slot(idx, new_slots[idx] if 0 <= idx < len(new_slots) else None)


def _reload_engine():
    """Chiede il reload al motore; ritorna (ok, avviso)."""
    try:
        ctl({"cmd": "reload"})
        return True, ""
    except Exception as exc:
        return False, ("motore non raggiungibile (%s): la modifica e' salvata "
                       "e sara' attiva al prossimo avvio" % exc)


def _preset_filename(raw):
    """Nome file di un preset validato, oppure None se non e' accettabile.

    Solo basename semplici con estensione .json (case-insensitive): niente
    separatori di path, niente "..", niente caratteri di controllo. Vale sia
    per il download sia per l'upload, cosi' non si esce mai da PRESET_DIR.
    """
    name = (raw or "").strip()
    if not name or name.startswith(".") or name != os.path.basename(name):
        return None
    if any(ch in name for ch in ("/", "\\", "\x00")) or ".." in name:
        return None
    if any(ord(ch) < 32 for ch in name):
        return None
    if len(name) <= len(".json") or not name.lower().endswith(".json"):
        return None
    return name


# ── Interfaccia audio ──────────────────────────────────────────────────────

AUDIO_DEFAULTS = {"device": "hw:XTONE", "buffer": 64, "periods": 3, "input": 0,
                  "output": 0}
AUDIO_RATE = 48000  # fisso: NAM/IR/accordatore assumono 48 kHz
AUDIO_LIMITS = {"buffer": (16, 2048), "periods": (2, 8), "input": (0, 1),
                "output": (0, 2)}
# Etichette dei canali di cattura. Il numero fisico (1, 2) e' quello serigrafato
# sull'interfaccia, il lato (L, R) e' quello del flusso stereo, l'indice e' il
# valore salvato in presets.json: con tutte e tre le informazioni si sceglie
# senza doverle dedurre. Su una Scarlett la chitarra sta di solito sull'ingresso
# 2, e prima l'etichetta "Canale 1 (L)" non lo rendeva evidente.
AUDIO_INPUTS = [
    {"index": 0, "label": "Ingresso 1 (L) — canale 0"},
    {"index": 1, "label": "Ingresso 2 (R) — canale 1"},
]
AUDIO_OUTPUTS = [
    {"index": 0, "label": "Stereo L/R"},
    {"index": 1, "label": "Canale 1"},
    {"index": 2, "label": "Canale 2"},
]


def _read_presets():
    """Legge config/presets.json. File assente = oggetto vuoto; JSON rotto = errore."""
    try:
        with open(PRESETS_CFG) as f:
            raw = json.load(f)
    except FileNotFoundError:
        return {}
    if not isinstance(raw, dict):
        raise ValueError("presets.json: la radice deve essere un oggetto")
    return raw


def audio_config():
    """Config audio normalizzata (default se il blocco manca o e' incompleto)."""
    cfg = dict(AUDIO_DEFAULTS)
    raw = _read_presets()
    block = raw.get("audio")
    if not isinstance(block, dict):
        return cfg
    device = block.get("device")
    if isinstance(device, str) and device.strip():
        cfg["device"] = device.strip()
    for key in ("buffer", "periods", "input", "output"):
        value = block.get(key)
        if isinstance(value, int) and not isinstance(value, bool):
            cfg[key] = max(AUDIO_LIMITS[key][0], min(AUDIO_LIMITS[key][1], value))
        elif value is not None:
            # Tipo sbagliato nel file: si resta al default invece di far
            # fallire la UI; il motore fa lo stesso clamp.
            cfg[key] = AUDIO_DEFAULTS[key]
    return cfg


def _validate_audio(data, current):
    """Valida il POST e restituisce il blocco normalizzato.

    Solleva ValueError con un messaggio mostrabile nella UI.
    """
    if not isinstance(data, dict):
        raise ValueError("corpo JSON non valido")
    out = dict(current)

    if "device" in data:
        device = data["device"]
        if not isinstance(device, str):
            raise ValueError("device deve essere una stringa")
        device = device.strip()
        if not device:
            raise ValueError("device non puo' essere vuoto (es. hw:XTONE)")
        if len(device) > 128:
            raise ValueError("device troppo lungo (max 128 caratteri)")
        # Su Linux il device e' un PCM ALSA (hw:XTONE, plughw:CARD,DEV): lo
        # spazio non ha senso e va fermato subito, con un messaggio chiaro.
        # Su macOS il device e' il nome del dispositivo ("Scarlett Solo USB"),
        # dove lo spazio e' la norma: qui la regola non si applica.
        bad = any(ord(ch) < 32 for ch in device)
        if not bad and not (_IS_MAC or _IS_WIN) and any(ch.isspace() for ch in device):
            bad = True
        if bad:
            raise ValueError("device non puo' contenere spazi o caratteri di controllo")
        out["device"] = device

    for key in ("buffer", "periods", "input", "output"):
        if key not in data:
            continue
        value = data[key]
        if isinstance(value, bool) or not isinstance(value, int):
            raise ValueError("%s deve essere un intero" % key)
        lo, hi = AUDIO_LIMITS[key]
        if not lo <= value <= hi:
            raise ValueError("%s deve stare fra %d e %d" % (key, lo, hi))
        out[key] = value
    return out


def _write_audio(cfg):
    """Salva il solo blocco audio, in modo atomico, con backup del file vivo."""
    raw = _read_presets()
    raw["audio"] = {"device": cfg["device"],
                    "buffer": cfg["buffer"],
                    "periods": cfg["periods"],
                    "input": cfg["input"],
                    "output": cfg["output"]}
    _write_presets_cfg(raw)


def _write_presets_cfg(raw):
    """Scrittura atomica di config/presets.json, con backup del precedente."""
    tmp = PRESETS_CFG + ".tmp"
    try:
        parent = os.path.dirname(PRESETS_CFG)
        if parent:
            os.makedirs(parent, exist_ok=True)
        if os.path.exists(PRESETS_CFG):
            _backup_file(PRESETS_CFG)
            mode = os.stat(PRESETS_CFG).st_mode & 0o777
        else:
            mode = 0o644
        with open(tmp, "w") as f:
            json.dump(raw, f, indent=2)
            f.write("\n")
        os.chmod(tmp, mode)
        os.replace(tmp, PRESETS_CFG)
    finally:
        if os.path.exists(tmp):
            try:
                os.unlink(tmp)
            except OSError:
                pass


def nam_config():
    """Opzione globale "Run A2 Full" (presets.json -> nam.full)."""
    raw = _read_presets()
    block = raw.get("nam")
    full = False
    if isinstance(block, dict) and isinstance(block.get("full"), bool):
        full = block["full"]
    return {"full": full}


def _write_nam(full):
    """Scrive nam.full conservando il resto del blocco e del file."""
    raw = _read_presets()
    block = raw.get("nam")
    if not isinstance(block, dict):
        block = {}
    block["full"] = bool(full)
    raw["nam"] = block
    _write_presets_cfg(raw)


def _files_dir(kind):
    """Directory dei modelli o delle IR; ValueError per un kind sconosciuto."""
    if kind not in ("models", "irs"):
        raise ValueError("kind deve essere models o irs")
    return os.path.join(ROOT, "models" if kind == "models" else "irs")


def _files_ext(kind):
    return ".nam" if kind == "models" else ".wav"


def presets_using_file(kind, name):
    """Nomi (senza .json) dei preset che citano questo modello o questa IR.

    Serve prima di cancellare: togliere un file non ferma il motore (lo slot
    va in bypass) ma quei preset smettono di suonare come l'utente si aspetta,
    quindi la UI deve poterlo dire invece di scoprirlo a orecchio.
    """
    slot_name = "amp" if kind == "models" else "ir"
    prefix = "models/" if kind == "models" else "irs/"
    hits = []
    try:
        files = sorted(os.listdir(PRESET_DIR))
    except OSError:
        return hits
    for fn in files:
        if not fn.endswith(".json"):
            continue
        try:
            with open(os.path.join(PRESET_DIR, fn)) as f:
                data = json.load(f)
        except (OSError, ValueError):
            continue
        if not isinstance(data, dict):
            continue
        slots = data.get("slots")
        slot = (slots.get(slot_name) if isinstance(slots, dict) else None) or {}
        ref = slot.get("file") if isinstance(slot, dict) else None
        if not isinstance(ref, str) or not ref:
            continue
        # I preset scrivono "models/x.nam"; l'upload salva il basename.
        if ref == prefix + name or os.path.basename(ref) == name:
            hits.append(fn[:-5])
    return hits


def delete_file(kind, name, force=False):
    """Cancella un modello o una IR. Ritorna (payload, codice HTTP).

    Il controllo del percorso e' lo stesso dell'upload: solo basename con
    l'estensione giusta, niente "..", niente sottodirectory. Se il file e'
    citato da qualche preset e force e' falso si risponde 409 con l'elenco:
    la UI chiede conferma e ripete con force.
    """
    try:
        d = _files_dir(kind)
    except ValueError as exc:
        return {"error": str(exc)}, 400
    ext = _files_ext(kind)
    name = os.path.basename(str(name or "")).strip()
    if (not name or name.startswith(".") or ".." in name
            or not name.lower().endswith(ext)):
        return {"error": "serve un file %s" % ext}, 400
    base = os.path.realpath(d)
    path = os.path.realpath(os.path.join(base, name))
    if os.path.dirname(path) != base:
        return {"error": "percorso non valido"}, 400
    if not os.path.isfile(path):
        return {"error": "file non trovato: %s" % name}, 404
    used = presets_using_file(kind, name)
    if used and not force:
        return ({"error": "%s e' usato da %d preset" % (name, len(used)),
                 "used_by": used}, 409)
    try:
        os.unlink(path)
    except OSError as exc:
        return {"error": "cancellazione fallita: %s" % exc}, 500
    return {"ok": True, "name": name, "used_by": used}, 200


_APLAY_RE = re.compile(
    r"^\s*card\s+(\d+):\s+(\S+)\s+\[([^\]]*)\],\s*"
    r"device\s+(\d+):\s+(.*?)\s+\[([^\]]*)\]\s*$")


def parse_aplay_l(text):
    """Estrae le card da `aplay -l` senza grep fragili.

    Formato di riferimento:
      card 1: XTONE [XTONE], device 0: USB Audio [USB Audio]
    Restituisce dict con card/device/name/id e i nomi PCM pronti per la UI.
    """
    devices = []
    for line in (text or "").splitlines():
        match = _APLAY_RE.match(line)
        if not match:
            continue
        card, card_id, card_name, dev, dev_name, dev_id = match.groups()
        card = int(card)
        dev = int(dev)
        card_id = card_id.strip()
        name = (dev_name or card_name or card_id).strip()
        pcm = "hw:%s" % card_id if dev == 0 else "hw:%s,%d" % (card_id, dev)
        plughw = ("plughw:%s" % card_id if dev == 0
                  else "plughw:%s,%d" % (card_id, dev))
        devices.append({
            "card": card,
            "device": dev,
            "name": name,
            "id": card_id,
            "pcm": pcm,
            "plughw": plughw,
            "label": "%s — %s (card %d, device %d)" % (card_id, name, card, dev),
        })
    return devices


MIDI_CFG = (os.environ.get("NAMZERO_MIDI_CONFIG")
            or os.path.join(ROOT, "config/midi.json"))


def midi_devices():
    """Porte MIDI viste dal sistema, chieste al motore.

    Il motore e' l'unico che sa enumerarle allo stesso modo in cui poi le apre:
    su Linux con i hint di ALSA (hw:XTONE, hw:V106), su macOS con CoreMIDI
    (iCON G_Boar V1.03). Enumerarle qui con un comando di sistema diverso
    vorrebbe dire mostrare nomi che poi non si aprono.
    """
    vuoto = {"sources": [], "destinations": [], "error": ""}
    engine = os.path.join(APP, "namzero-lite")
    if not os.access(engine, os.X_OK):
        vuoto["error"] = "motore non trovato: %s" % engine
        return vuoto
    try:
        proc = subprocess.run([engine, "--list-midi-devices"],
                              capture_output=True, text=True, timeout=5)
    except (OSError, subprocess.SubprocessError) as exc:
        vuoto["error"] = str(exc)
        return vuoto
    out = (proc.stdout or "").strip()
    if proc.returncode != 0 or not out:
        vuoto["error"] = ((proc.stderr or "").strip()
                          or "elenco delle porte MIDI non disponibile")
        return vuoto
    try:
        data = json.loads(out)
    except ValueError as exc:
        vuoto["error"] = "risposta non leggibile dal motore: %s" % exc
        return vuoto
    return {
        "sources": [x for x in data.get("sources", []) if isinstance(x, str)],
        "destinations": [x for x in data.get("destinations", []) if isinstance(x, str)],
        "error": "",
    }


# Le azioni comandabili da MIDI: gli stessi nomi di namzero::MidiAction nel
# motore. Servono a validare il blocco "triggers".
_MIDI_ACTIONS = ("gate", "comp", "filter", "drive", "mod",
                 "amp", "ir", "delay", "reverb")
# Chiavi dei trigger per le selezioni di tipo e il boost: stesse di
# namzero::select_key() nel motore. "mod.tremolo" sceglie la variante, non
# accende lo slot mod.
_MIDI_SELECT_KEYS = (
    "mod.tremolo", "mod.univibe", "mod.flanger", "mod.phaser", "mod.chorus",
    "drive.fuzz", "drive.klon", "drive.tubescreamer",
    "delay.stereo", "delay.ping_pong", "delay.ping_pong_stereo",
    "boost",
)


# I CC validi: -1 significa "nessun binding", il resto e' 0..127.
def _cc_ok(v):
    return isinstance(v, int) and not isinstance(v, bool) and (v == -1 or 0 <= v <= 127)


def _channel_ok(v):
    return isinstance(v, int) and not isinstance(v, bool) and 1 <= v <= 16


def _midi_error(msg):
    raise ValueError(msg)


def _validate_midi(data):
    """Valida il blocco MIDI e restituisce una copia normalizzata.

    Si accettano solo i campi che il motore legge davvero: un refuso nella UI
    (o in un file importato) deve dare un errore chiaro qui invece di essere
    ignorato in silenzio al prossimo riavvio del motore.
    """
    if not isinstance(data, dict):
        _midi_error("config MIDI non valida")
    out = {}

    if "enabled" in data:
        if not isinstance(data["enabled"], bool):
            _midi_error("enabled deve essere true o false")
        out["enabled"] = data["enabled"]

    if "devices" in data:
        devs = data["devices"]
        if not isinstance(devs, list) or not all(isinstance(d, str) for d in devs):
            _midi_error("devices deve essere un elenco di nomi")
        if len(devs) > 8:
            _midi_error("troppi device: massimo 8")
        for d in devs:
            if len(d) > 128:
                _midi_error("nome di device troppo lungo (max 128 caratteri)")
            if any(ord(ch) < 32 for ch in d):
                _midi_error("nome di device con caratteri di controllo")
        out["devices"] = [d.strip() for d in devs if d.strip()]

    if "switches" in data:
        if data["switches"] not in ("any", "edge"):
            _midi_error("switches deve essere \"any\" o \"edge\"")
        out["switches"] = data["switches"]

    if "expression_ccs" in data:
        v = data["expression_ccs"]
        if not isinstance(v, list) or not v:
            _midi_error("expression_ccs deve essere un elenco non vuoto")
        for x in v:
            if not _cc_ok(x) or x < 0:
                _midi_error("expression_ccs: valori fra 0 e 127")
        out["expression_ccs"] = v

    for key in ("expression_min_raw", "expression_max_raw"):
        if key in data:
            v = data[key]
            if not isinstance(v, int) or isinstance(v, bool) or not 0 <= v <= 127:
                _midi_error("%s deve essere fra 0 e 127" % key)
            out[key] = v

    if "expression_invert" in data:
        if not isinstance(data["expression_invert"], bool):
            _midi_error("expression_invert deve essere true o false")
        out["expression_invert"] = data["expression_invert"]

    for key, lo, hi in (("wah_threshold", 0.0, 1.0),
                        ("wah_release_threshold", 0.0, 1.0)):
        if key in data:
            v = data[key]
            if not isinstance(v, (int, float)) or isinstance(v, bool) or not lo <= v <= hi:
                _midi_error("%s deve stare fra %s e %s" % (key, lo, hi))
            out[key] = float(v)
    for key in ("wah_engage_ms", "wah_release_ms"):
        if key in data:
            v = data[key]
            if not isinstance(v, int) or isinstance(v, bool) or not 0 <= v <= 5000:
                _midi_error("%s deve stare fra 0 e 5000" % key)
            out[key] = v
    if "wah_invert" in data:
        if not isinstance(data["wah_invert"], bool):
            _midi_error("wah_invert deve essere true o false")
        out["wah_invert"] = data["wah_invert"]

    for blocco in ("cc", "mod_select", "drive_select", "delay_select"):
        if blocco not in data:
            continue
        v = data[blocco]
        if not isinstance(v, dict):
            _midi_error("%s deve essere un oggetto" % blocco)
        for k, cc in v.items():
            if not _cc_ok(cc):
                _midi_error("%s.%s: CC fra -1 (disattivato) e 127" % (blocco, k))
        out[blocco] = v

    if "boost" in data:
        b = data["boost"]
        if not isinstance(b, dict):
            _midi_error("boost deve essere un oggetto")
        if "cc" in b and not _cc_ok(b["cc"]):
            _midi_error("boost.cc fra -1 e 127")
        if "db" in b:
            v = b["db"]
            if not isinstance(v, (int, float)) or isinstance(v, bool) or not -24 <= v <= 24:
                _midi_error("boost.db deve stare fra -24 e 24")
        out["boost"] = b

    if "expression" in data:
        e = data["expression"]
        if not isinstance(e, dict):
            _midi_error("expression deve essere un oggetto")
        ex = dict(e)
        for key in ("min_raw", "max_raw"):
            if key in ex:
                v = ex[key]
                if not isinstance(v, int) or isinstance(v, bool) or not 0 <= v <= 127:
                    _midi_error("expression.%s deve essere fra 0 e 127" % key)
        if "ccs" in ex:
            v = ex["ccs"]
            if not isinstance(v, list) or not v:
                _midi_error("expression.ccs deve essere un elenco non vuoto")
            for x in v:
                if not _cc_ok(x) or x < 0:
                    _midi_error("expression.ccs: valori fra 0 e 127")
        if "invert" in ex and not isinstance(ex["invert"], bool):
            _midi_error("expression.invert deve essere true o false")
        out["expression"] = ex

    if "wah_autoengage" in data:
        w = data["wah_autoengage"]
        if not isinstance(w, dict):
            _midi_error("wah_autoengage deve essere un oggetto")
        wa = dict(w)
        for key in ("threshold", "release_threshold"):
            if key in wa:
                v = wa[key]
                if not isinstance(v, (int, float)) or isinstance(v, bool) or not 0 <= v <= 1:
                    _midi_error("wah_autoengage.%s deve stare fra 0 e 1" % key)
                wa[key] = float(v)
        for key in ("engage_ms", "release_ms"):
            if key in wa:
                v = wa[key]
                if not isinstance(v, int) or isinstance(v, bool) or not 0 <= v <= 5000:
                    _midi_error("wah_autoengage.%s deve stare fra 0 e 5000" % key)
        if "invert" in wa and not isinstance(wa["invert"], bool):
            _midi_error("wah_autoengage.invert deve essere true o false")
        out["wah_autoengage"] = wa

    if "looper" in data:
        lp = data["looper"]
        if not isinstance(lp, dict):
            _midi_error("looper deve essere un oggetto")
        lo = dict(lp)
        for key in ("toggle", "stop", "clear"):
            if key in lo and not _cc_ok(lo[key]):
                _midi_error("looper.%s: CC fra -1 (disattivato) e 127" % key)
        out["looper"] = lo

    if "ble" in data:
        b = data["ble"]
        if not isinstance(b, dict):
            _midi_error("ble deve essere un oggetto")
        bl = dict(b)
        if "socket" in bl:
            v = bl["socket"]
            if not isinstance(v, str) or not v.strip():
                _midi_error("ble.socket non puo' essere vuoto")
            if len(v) > 128:
                _midi_error("ble.socket troppo lungo (max 128 caratteri)")
            if any(ord(ch) < 32 for ch in v):
                _midi_error("ble.socket con caratteri di controllo")
            bl["socket"] = v.strip()
        out["ble"] = bl

    if "triggers" in data:
        # Ogni azione puo' essere comandata da un CC o da un Program Change su
        # un canale preciso: e' cosi' che una pedaliera che manda PC (e non CC)
        # puo' comandare un effetto. Vedi docs/midi.md.
        t = data["triggers"]
        if not isinstance(t, dict):
            _midi_error("triggers deve essere un oggetto")
        trg = {}
        for azione, regola in t.items():
            if azione not in _MIDI_ACTIONS and azione not in _MIDI_SELECT_KEYS:
                _midi_error("triggers: chiave sconosciuta \"%s\" (ammesse: %s)"
                            % (azione, ", ".join(_MIDI_ACTIONS + _MIDI_SELECT_KEYS)))
            # null = "togli questa mappatura": la chiave sparisce dal file al
            # salvataggio. Senza questo, una riga svuotata nella UI restava nel
            # file (il salvataggio fonde i blocchi) e continuava a comandare.
            if regola is None:
                trg[azione] = None
                continue
            if not isinstance(regola, dict):
                _midi_error("triggers.%s deve essere un oggetto" % azione)
            kind = regola.get("kind")
            if kind not in ("cc", "pc"):
                _midi_error("triggers.%s.kind deve essere \"cc\" o \"pc\"" % azione)
            num = regola.get("num")
            if not isinstance(num, int) or isinstance(num, bool) or not 0 <= num <= 127:
                _midi_error("triggers.%s.num deve essere fra 0 e 127" % azione)
            ch = regola.get("channel")
            if not _channel_ok(ch):
                _midi_error("triggers.%s.channel deve essere fra 1 e 16" % azione)
            regola_out = {"kind": kind, "num": num, "channel": ch}
            if "led" in regola:
                led = regola["led"]
                if not isinstance(led, int) or isinstance(led, bool) or not 0 <= led <= 7:
                    _midi_error("triggers.%s.led deve stare fra 0 e 7 "
                                "(la G-Board ha 8 LED)" % azione)
                regola_out["led"] = led
            trg[azione] = regola_out
        # Due righe identiche (stesso tipo, numero e canale) farebbero scattare
        # due azioni con una sola pressione: il motore prenderebbe la prima e
        # l'altra resterebbe invisibile. Meglio fermarsi qui, dicendo quali.
        mappate = [(a, r) for a, r in trg.items() if r is not None]
        for i, (azione, regola) in enumerate(mappate):
            for altra, altra_regola in mappate[:i]:
                if (regola["kind"] != altra_regola["kind"] or
                        regola["num"] != altra_regola["num"]):
                    continue
                if regola["channel"] != altra_regola["channel"]:
                    continue
                _midi_error("triggers: \"%s\" e \"%s\" usano lo stesso %s %d "
                            "sul canale %d: una sola azione per messaggio"
                            % (altra, azione,
                               "PC" if regola["kind"] == "pc" else "CC",
                               regola["num"], regola["channel"]))
        out["triggers"] = trg

    if "gboard" in data:
        g = data["gboard"]
        if not isinstance(g, dict):
            _midi_error("gboard deve essere un oggetto")
        gb = dict(g)
        if "device" in gb:
            if not isinstance(gb["device"], str) or len(gb["device"]) > 128:
                _midi_error("gboard.device non valido")
            if any(ord(ch) < 32 for ch in gb["device"]):
                _midi_error("gboard.device con caratteri di controllo")
        for key in ("boost_cc",):
            if key in gb and not _cc_ok(gb[key]):
                _midi_error("gboard.%s fra -1 e 127" % key)
        for key in ("mod_cc", "drive_cc"):
            if key in gb:
                v = gb[key]
                if not isinstance(v, list) or not all(_cc_ok(x) for x in v):
                    _midi_error("gboard.%s: elenco di CC fra -1 e 127" % key)
        for key in ("boost_led",):
            if key in gb:
                v = gb[key]
                if not isinstance(v, int) or isinstance(v, bool) or not -1 <= v <= 127:
                    _midi_error("gboard.%s: nota fra -1 e 127" % key)
        for key in ("mod_led", "drive_led"):
            if key in gb:
                v = gb[key]
                if not isinstance(v, list) or not all(
                        isinstance(x, int) and not isinstance(x, bool) and -1 <= x <= 127
                        for x in v):
                    _midi_error("gboard.%s: note fra -1 e 127" % key)
        for key in ("preset_pc", "pc_effects"):
            if key in gb and not isinstance(gb[key], bool):
                _midi_error("gboard.%s deve essere true o false" % key)
        for key in ("pc_effects_channel", "pc_preset_channel"):
            if key in gb and not _channel_ok(gb[key]):
                _midi_error("gboard.%s fra 1 e 16" % key)
        out["gboard"] = gb

    return out


def midi_config():
    """Contenuto di midi.json, o un oggetto vuoto se il file manca."""
    try:
        with open(MIDI_CFG) as f:
            data = json.load(f)
    except (OSError, ValueError):
        return {}
    return data if isinstance(data, dict) else {}


def _write_midi(patch):
    """Fonde il patch nella config esistente e salva in modo atomico.

    Si fonde e non si sostituisce: la UI puo' mandare solo le sezioni che ha
    toccato senza cancellare il resto del file (cheservirebbe a chi edita a
    mano altre chiavi).

    Un valore null toglie la chiave invece di scriverla: e' cosi' che una riga
    svuotata nella UI smette davvero di comandare (una fusione a sola aggiunta
    lasciava in vita la mappatura tolta).
    """
    raw = midi_config()
    for k, v in patch.items():
        if v is None:
            raw.pop(k, None)
            continue
        if isinstance(v, dict):
            dst = raw.get(k)
            if not isinstance(dst, dict):
                dst = {}
            for kk, vv in v.items():
                if vv is None:
                    dst.pop(kk, None)
                else:
                    dst[kk] = vv
            raw[k] = dst
        else:
            raw[k] = v
    tmp = MIDI_CFG + ".tmp"
    try:
        parent = os.path.dirname(MIDI_CFG)
        if parent:
            os.makedirs(parent, exist_ok=True)
        if os.path.exists(MIDI_CFG):
            _backup_file(MIDI_CFG)
            mode = os.stat(MIDI_CFG).st_mode & 0o777
        else:
            mode = 0o644
        with open(tmp, "w") as f:
            json.dump(raw, f, indent=2)
            f.write("\n")
        os.chmod(tmp, mode)
        os.replace(tmp, MIDI_CFG)
    except OSError as exc:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise ValueError("salvataggio midi.json: %s" % exc)
    return raw


def _midi_reload():
    """Chiede al motore di rileggere midi.json (re-exec, stesso PID).

    A differenza dell'audio non si aspetta una conferma: il motore riparte e
    riapre le porte MIDI, e non c'e' un campo che lo distingua in modo
    affidabile come boot_id per l'audio. Si riporta solo se il comando e'
    arrivato.
    """
    try:
        ctl({"cmd": "reload"})
    except Exception as exc:
        return {"reloaded": False,
                "warning": "motore non raggiungibile (%s): config salvata, "
                           "sara' applicata al prossimo avvio" % exc}
    return {"reloaded": True}


def audio_devices_from_engine():
    """Elenco device chiesto al motore, per le piattaforme senza `aplay -l`.

    Su macOS (CoreAudio) e su Windows (WASAPI) l'elenco non si puo' dedurre da
    un comando di sistema: solo il backend sa quali device possono fare duplex
    su un solo device (ingresso e uscita insieme), che e' il vincolo vero del
    motore. Elencarli qui in altro modo vorrebbe dire mostrare nella UI device
    che poi non si aprono.

    Su Windows l'eseguibile si chiama namzero-lite.exe: `os.path.join` senza
    estensione non basta, perche' CreateProcess non la aggiunge da solo quando
    il percorso e' assoluto con estensione implicita.
    """
    devices = []
    error = ""
    engine = os.path.join(APP, "namzero-lite.exe" if _IS_WIN else "namzero-lite")
    os_label = "Windows" if _IS_WIN else "macOS"
    try:
        proc = subprocess.run([engine, "--list-audio-devices"],
                              capture_output=True, text=True, timeout=5)
        raw = (proc.stdout or "").strip()
        if proc.returncode != 0 or not raw:
            error = (proc.stderr or "").strip() or "elenco device non disponibile"
            return {"devices": devices, "error": error}
        for d in json.loads(raw):
            name = d.get("name") or ""
            if not name:
                continue
            devices.append({
                "card": None,
                "device": None,
                # Qui il "nome" E' l'identificativo con cui si apre il
                # device: niente varianti hw/plughw, non esistono.
                "name": name,
                "id": name,
                "pcm": name,
                "plughw": None,
                "native": True,
                "label": "%s — %d in / %d out a %d Hz%s"
                         % (name, d.get("in", 0), d.get("out", 0),
                            d.get("rate", 0),
                            " (predefinito)" if d.get("default") else ""),
            })
    except (OSError, subprocess.SubprocessError, ValueError) as exc:
        error = str(exc)
    devices.insert(0, {
        "card": None, "device": None,
        "name": "Device di sistema (predefinito di %s)" % os_label,
        "id": "default", "pcm": "default", "plughw": None, "native": True,
        "label": "default — device predefinito di %s" % os_label,
    })
    return {"devices": devices, "error": error}


def audio_devices():
    """Elenco device da `aplay -l`, con `default` in testa."""
    if _IS_MAC or _IS_WIN:
        return audio_devices_from_engine()
    devices = []
    error = ""
    try:
        proc = subprocess.run(["aplay", "-l"], capture_output=True, text=True,
                              timeout=3)
        if proc.returncode == 0:
            devices = parse_aplay_l(proc.stdout)
        else:
            error = (proc.stderr or proc.stdout or "").strip()
    except (OSError, subprocess.SubprocessError) as exc:
        error = str(exc)
    # "default" non compare in aplay -l ma e' un PCM ALSA valido e utile come
    # fallback/alternativa: la UI lo mostra sempre in testa.
    devices.insert(0, {
        "card": None, "device": None,
        "name": "PCM di sistema (ALSA default)",
        "id": "default", "pcm": "default", "plughw": "default",
        "label": "default — PCM di sistema",
    })
    return {"devices": devices, "error": error}


def _audio_status():
    """Stato audio dal motore, senza i retry lunghi pensati per il cambio preset.

    Se il motore non risponde si restituisce open=false con il motivo: la web
    UI resta usabile e mostra l'errore.
    """
    try:
        st = _ctl_once(None)
    except Exception as exc:
        return {"open": False, "error": "motore non raggiungibile: %s" % exc}
    audio = st.get("audio") if isinstance(st, dict) else None
    if not isinstance(audio, dict):
        return {"open": False, "error": "stato audio assente nel motore"}
    return audio


def _audio_reload(cfg):
    """Chiede al motore il reload e aspetta che rinasca con la nuova config.

    Il re-exec mantiene il PID: si usa audio.boot_id per distinguere il nuovo
    processo da quello vecchio. Timeout ~8 s; la config e' gia' salvata anche
    se il reload non riesce.
    """
    before = _audio_status().get("boot_id")
    try:
        ctl({"cmd": "reload"})
    except Exception as exc:
        return {
            "reloaded": False,
            "warning": ("motore non raggiungibile (%s): config salvata, "
                        "sara' applicata al prossimo avvio" % exc),
            "status": _audio_status(),
        }

    deadline = time.time() + 8.0
    last = None
    while time.time() < deadline:
        last = _audio_status()
        same_boot = before is not None and last.get("boot_id") == before
        if (last.get("config_device") == cfg["device"] and not same_boot
                and "open" in last):
            return {"reloaded": True, "status": last}
        time.sleep(0.15)
    return {
        "reloaded": False,
        "warning": "il motore non ha confermato la nuova interfaccia audio",
        "status": last or _audio_status(),
    }


# ── WiFi: config e stato NM ────────────────────────────────────────────────

def _as_bool(value, default=False):
    if isinstance(value, bool):
        return value
    if isinstance(value, (int, float)):
        return value != 0
    if isinstance(value, str):
        return value.strip().lower() in ("1", "true", "yes", "on", "si", "sì")
    return default


def _clean_networks(nets):
    clean = []
    for net in nets or []:
        if not isinstance(net, dict):
            continue
        ssid = str(net.get("ssid", "")).strip()
        if not ssid:
            continue
        try:
            priority = int(net.get("priority", 0))
        except (TypeError, ValueError):
            priority = 0
        clean.append({"ssid": ssid,
                      "password": str(net.get("password", "")),
                      "priority": priority})
    return clean


def wifi_config():
    """Config WiFi normalizzata: reti note + blocco ap (default se assente)."""
    try:
        with open(WIFI) as f:
            raw = json.load(f)
    except Exception:
        raw = {}
    if not isinstance(raw, dict):
        raw = {}
    ap = dict(WIFI_AP_DEFAULT)
    raw_ap = raw.get("ap")
    if isinstance(raw_ap, dict):
        ap["enabled"] = _as_bool(raw_ap.get("enabled", ap["enabled"]),
                                 ap["enabled"])
        ap["ssid"] = str(raw_ap.get("ssid", ap["ssid"])).strip() or ap["ssid"]
        ap["password"] = str(raw_ap.get("password", ap["password"]))
    return {"networks": _clean_networks(raw.get("networks")), "ap": ap}


def _clean_ap(raw, current):
    """Valida il blocco ap del POST; solleva ValueError con un messaggio."""
    if not isinstance(raw, dict):
        raise ValueError("blocco ap non valido")
    ap = dict(current)
    if "enabled" in raw:
        ap["enabled"] = _as_bool(raw["enabled"], ap["enabled"])
    if "ssid" in raw:
        ap["ssid"] = str(raw["ssid"]).strip()
    if "password" in raw:
        ap["password"] = str(raw["password"])
    if not ap["ssid"]:
        raise ValueError("SSID AP mancante")
    if len(ap["ssid"].encode("utf-8")) > 32:
        raise ValueError("SSID AP troppo lungo (max 32 byte)")
    if ap["enabled"] and not 8 <= len(ap["password"]) <= 63:
        raise ValueError("password AP: servono 8-63 caratteri")
    return ap


def _write_wifi(cfg):
    tmp = WIFI + ".tmp"
    with open(tmp, "w") as f:
        json.dump(cfg, f, indent=2)
        f.write("\n")
    os.chmod(tmp, 0o600)
    os.replace(tmp, WIFI)


def _nm_get(obj_args, field, timeout=3):
    """Valore di un campo nmcli con -g, senza parsing di output fragile."""
    try:
        p = subprocess.run(["nmcli", "-g", field] + list(obj_args),
                           capture_output=True, text=True, timeout=timeout)
    except (OSError, subprocess.SubprocessError):
        return ""
    if p.returncode != 0:
        return ""
    return p.stdout.strip()


def _first_line(value):
    return value.strip().splitlines()[0].strip() if value and value.strip() else ""


def wifi_status():
    """Stato della radio per la UI: mode sta|ap|none + ssid/ip/ap_ssid."""
    cfg = wifi_config()
    out = {"mode": "none", "ssid": "", "ip": "",
           "ap_ssid": cfg["ap"]["ssid"]}
    try:
        state = _nm_get(["device", "show", "wlan0"], "GENERAL.STATE")
        code = state.split()[0] if state.split() else ""
        if code != "100":
            return out
        con = _first_line(_nm_get(["device", "show", "wlan0"],
                                  "GENERAL.CONNECTION"))
        if not con:
            return out
        mode = _first_line(_nm_get(["connection", "show", con],
                                   "802-11-wireless.mode"))
        ssid = (_first_line(_nm_get(["connection", "show", con],
                                    "802-11-wireless.ssid")) or con)
        ip = _first_line(_nm_get(["device", "show", "wlan0"], "IP4.ADDRESS"))
        if "/" in ip:
            ip = ip.split("/", 1)[0]
        out.update({"mode": "ap" if mode == "ap" or con == WIFI_AP_CON else "sta",
                    "ssid": ssid, "ip": ip})
    except Exception:
        pass
    return out


# ── HTTP ────────────────────────────────────────────────────────────────────

class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=WEB, **kwargs)

    def _pick_instance(self):
        """Selettore del bersaglio. Appiccicoso: l'ultimo ?instance= visto
        resta valido anche per le richieste successive che non lo riportano —
        la pagina carica ?instance nell'URL iniziale ma le sue chiamate JS
        (/api/cmd, /api/events) non lo propagano, e senza memoria il comando
        finiva sul percorso legacy (Errno 2). Un valore esplicito cambia
        bersaglio; alla prima richiesta del processo vale NAMZERO_INSTANCE.
        Con ?instance=last (o senza selezione mai fatta) il bersaglio e'
        l'istanza agganciata per ultima: la web UI comanda di default quella
        con l'editor aperto piu' di recente, senza URL costruiti a mano."""
        global _INSTANCE_PID
        q = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
        if "instance" in q:
            raw = q["instance"][0]
            # "last" = l'ultima agganciata; "device" = il percorso fisso
            # (standalone/device storici: il modo di tornare indietro dal
            # vivo di un'istanza plugin); iid "pid-N" = istanza precisa; un
            # pid intero va bene legacy (univoco solo se il pid ha una sola
            # istanza, altrimenti l'errore consiglia l'iid).
            if raw == "device" or not raw:
                _INSTANCE_PID = None
            else:
                _INSTANCE_PID = raw if not raw.isdigit() or raw == "last" \
                    else int(raw)
            return
        if _INSTANCE_PID is None:
            env_instance = os.environ.get("NAMZERO_INSTANCE")
            if env_instance and env_instance.isdigit():
                _INSTANCE_PID = int(env_instance)
            else:
                # Default: la piu' recente. Se non ce ne sono, il fallback
                # resta il percorso fisso (device/standalone storici) e la
                # risposta chiarisce perche'.
                _INSTANCE_PID = "last"

    def log_message(self, *args):
        pass

    def end_headers(self):
        # Niente cache per gli asset della UI. Dopo un aggiornamento del
        # pacchetto i file cambiano ma l'URL no: con la cache HTTP (o quella
        # della WebView) il browser continuava a mostrare la pagina vecchia,
        # e sembrava che il pacchetto nuovo non fosse installato. Gli asset
        # sono locali e piccoli: ricaricarli costa niente.
        #
        # no-store vale per tutti i file serviti da WEB; le risposte JSON e
        # SSE dei metodi sotto aggiungono le loro intestazioni, e in piu' qui
        # non si rompe nulla perche' end_headers() e' chiamata una volta sola
        # per risposta.
        if not getattr(self, "_no_store_sent", False):
            self._no_store_sent = True
            self.send_header("Cache-Control", "no-store, must-revalidate")
            self.send_header("Pragma", "no-cache")
        super().end_headers()

    def _write_body(self, body):
        """Scrive il corpo ignorando il client sparito.

        Capita spesso e non e' un errore del server: il browser cambia pagina
        mentre la risposta e' in volo, oppure un probe chiude appena letta
        l'intestazione. Senza questa guardia ogni caso lascia una traceback
        nei log e sembra un guasto.
        """
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError, OSError):
            pass

    def _json(self, obj, code=200):
        body = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self._write_body(body)

    def _html(self, markup, code=200):
        body = markup.encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self._write_body(body)

    def _t3k_config_page(self, problem, cfg):
        """Pagina mostrata al posto del redirect quando il client_id non va.

        Il client_id non si imposta dalla UI: e' configurazione, presente fin
        dalla prima installazione. Questa pagina spiega il problema e dove
        intervenire (config/tone3000.json), invece di lasciare l'utente davanti
        alla risposta grezza di TONE3000 ("invalid_client").
        """
        import html as _html
        self._html("""<!doctype html><html lang="it"><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>TONE3000 non configurato</title>
<style>
:root{color-scheme:dark}
body{margin:0;padding:24px;font:14px/1.5 system-ui,sans-serif;background:#15171c;color:#e6e9ef}
.box{max-width:640px;margin:0 auto}
h1{font-size:18px;margin:0 0 12px}
p{margin:8px 0}
.err{color:#f6a5a5}
code{background:#12151b;border:1px solid #2c3240;border-radius:4px;padding:1px 5px}
a{color:#4fd1c5}
</style></head><body><div class="box">
<h1>TONE3000 non e' configurato</h1>
<p class="err">@@PROBLEM@@</p>
<p>Il <code>client_id</code> vive in <code>config/tone3000.json</code> e arriva
   con il pacchetto. Se hai aggiornato da una versione precedente, il file puo'
   contenere ancora il segnaposto di esempio.</p>
<p>Per risolvere, imposta in quel file il client_id dell'applicazione
   registrata su TONE3000 (e' una publishable key, non un segreto), oppure
   reinstalla il pacchetto aggiornato.</p>
<p style="margin-top:18px"><a href="settings.html">Torna alle impostazioni</a></p>
</div></body></html>""".replace("@@PROBLEM@@", _html.escape(problem)))

    def _redirect(self, location):
        self.send_response(302)
        self.send_header("Location", location)
        self.end_headers()

    # ── Server-Sent Events ──────────────────────────────────────────────────
    # Una connessione ctl persistente per ogni client SSE. Il motore manda lo
    # stato in broadcast quando cambia; qui ogni riga diventa "data: <json>".
    # Il bridge resta connesso anche durante il re-exec del motore: se la
    # socket cade si riconnette in background e il browser non se ne accorge.
    # Il keepalive verso il motore ("ping") e' separato dall'heartbeat SSE:
    # il motore chiude i client che non mandano comandi da ~10 s, quindi il
    # ping parte ogni 4 s; il commento ": heartbeat" va al browser ogni 15 s.
    def _sse_plugin(self, pid):
        """Stream SSE di un'istanza plugin: si abbona agli spunti di stato
        della sua connessione (il formato e' lo stesso del ramo motore)."""
        self.close_connection = True
        try:
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream; charset=utf-8")
            self._no_store_sent = True
            self.send_header("Cache-Control", "no-cache, no-transform")
            self.send_header("Connection", "close")
            self.send_header("X-Accel-Buffering", "no")
            self.end_headers()
            self.wfile.write(b"retry: 1500\n\n")
            self.wfile.flush()
        except OSError:
            return
        last_ver = -1
        last_beat = time.time()
        try:
            while True:
                try:
                    ctx = _plugin_ctx(pid)
                except LookupError:
                    ctx = None  # ambiguo: come assente, lo stream resta in attesa
                if ctx is None:
                    # Istanza non collegata: si resta in attesa (l'editor puo'
                    # aprirsi dopo) senza far morire lo stream.
                    now = time.time()
                    if now - last_beat >= 15.0:
                        self.wfile.write(b": heartbeat\n\n")
                        self.wfile.flush()
                        last_beat = now
                    time.sleep(0.3)
                    continue
                with ctx.cond:
                    if ctx.ver == last_ver:
                        ctx.cond.wait(0.5)
                    ver = ctx.ver
                    st = ctx.last_state
                if ver != last_ver and st is not None:
                    last_ver = ver
                    self.wfile.write(b"data: " + json.dumps(st).encode()
                                     + b"\n\n")
                    self.wfile.flush()
                now = time.time()
                if now - last_beat >= 15.0:
                    self.wfile.write(b": heartbeat\n\n")
                    self.wfile.flush()
                    last_beat = now
        except (BrokenPipeError, ConnectionResetError, OSError):
            return

    def _sse(self):
        self.close_connection = True
        try:
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream; charset=utf-8")
            # end_headers() aggiungerebbe un secondo Cache-Control: qui il
            # valore e' gia' quello giusto per uno stream, e il flag lo dice.
            self._no_store_sent = True
            self.send_header("Cache-Control", "no-cache, no-transform")
            self.send_header("Connection", "close")
            self.send_header("X-Accel-Buffering", "no")
            self.end_headers()
            self.wfile.write(b"retry: 1500\n\n")
            self.wfile.flush()
        except OSError:
            return

        sock = None
        buf = b""
        last_beat = time.time()
        last_ping = 0.0
        try:
            while True:
                if sock is None:
                    try:
                        sock = _ctl_open()
                        buf = b""
                        last_ping = 0.0
                    except OSError:
                        if sock is not None:
                            sock.close()
                        sock = None
                        # Motore in re-exec o non ancora partito: si riprova
                        # senza chiudere lo stream SSE.
                        time.sleep(0.2)
                        now = time.time()
                        if now - last_beat >= 15.0:
                            self.wfile.write(b": heartbeat\n\n")
                            self.wfile.flush()
                            last_beat = now
                        continue

                try:
                    # Si aspetta sia il motore sia il client: se il browser
                    # chiude la connessione, recv() torna 0 e si esce subito
                    # (senza aspettare l'heartbeat dei 15 s).
                    ready, _, _ = select.select([sock, self.connection], [], [], 0.25)
                except OSError:
                    ready = []
                if self.connection in ready:
                    try:
                        junk = self.connection.recv(4096)
                    except OSError:
                        junk = b""
                    if not junk:
                        return
                    ready = [s for s in ready if s is not self.connection]
                if sock in ready:
                    try:
                        data = sock.recv(65536)
                    except OSError:
                        data = b""
                    if not data:
                        # Motore riavviato (o socket chiusa): si riconnette.
                        sock.close()
                        sock = None
                        continue
                    buf += data
                    while b"\n" in buf:
                        line, buf = buf.split(b"\n", 1)
                        line = line.strip()
                        if not line:
                            continue
                        self.wfile.write(b"data: " + line + b"\n\n")
                        self.wfile.flush()

                now = time.time()
                if now - last_ping >= 4.0:
                    try:
                        sock.sendall(b'{"cmd":"ping"}\n')
                    except OSError:
                        sock.close()
                        sock = None
                    last_ping = now
                if now - last_beat >= 15.0:
                    self.wfile.write(b": heartbeat\n\n")
                    self.wfile.flush()
                    last_beat = now
        except (BrokenPipeError, ConnectionResetError, OSError):
            return
        finally:
            if sock is not None:
                try:
                    sock.close()
                except OSError:
                    pass

    def do_GET(self):
        self._pick_instance()
        if self.path.split("?", 1)[0] == "/api/events":
            target = _target_instance()
            if target is not None:
                self._sse_plugin(target)
            else:
                self._sse()
            return
        path = self.path.split("?", 1)[0]
        if path == "/api/instances":
            # Elenco delle istanze plugin collegate al manager (la "tabella
            # del registro"): per aprire la UI sull'istanza giusta con
            # ?instance=<iid>. Con piu' istanze dello stesso host e' l'unico
            # modo per distinguerle (il pid e' lo stesso per tutte).
            try:
                with _PLUGINS_LOCK:
                    rows = [{"iid": c.iid, "pid": c.pid, "kind": c.kind,
                             "label": c.label} for c in _PLUGINS.values()]
            except Exception as exc:
                self._json({"error": str(exc)}, 500)
                return
            self._json({"instances": rows})
            return
        if path == "/api/audio/devices":
            try:
                self._json(audio_devices())
            except Exception as exc:
                self._json({"error": str(exc)}, 500)
            return
        if path == "/api/audio":
            try:
                cfg = audio_config()
                status = _audio_status()
                self._json({"ok": True, **cfg, "rate": AUDIO_RATE,
                            "inputs": AUDIO_INPUTS, "outputs": AUDIO_OUTPUTS,
                            "status": status})
            except Exception as exc:
                self._json({"error": str(exc)}, 500)
            return
        if path == "/api/nam":
            try:
                self._json({"ok": True, **nam_config()})
            except Exception as exc:
                self._json({"error": str(exc)}, 500)
            return
        if path == "/api/midi":
            try:
                self._json({"ok": True,
                            "devices": midi_devices(),
                            "config": midi_config()})
            except Exception as exc:
                self._json({"error": str(exc)}, 500)
            return
        if path == "/api/mode":
            self._json({"mode": detect_mode()})
            return
        if path == "/api/ping":
            # Identita' del servizio: serve al launcher per non scambiare per
            # proprio un altro processo che occupa la stessa porta. Il campo
            # "root" distingue anche due istanze nostre con dati diversi
            # (es. un vecchio web server rimasto attivo come root in /root).
            # "version" serve a capire a colpo d'occhio quale build sta
            # rispondendo: senza, una copia di sviluppo e quella installata
            # sono indistinguibili anche via curl.
            self._json({"app": "namzero-lite", "version": app_version(),
                        "pid": os.getpid(),
                        "root": os.path.realpath(ROOT)})
            return
        if path == "/api/presets/download":
            q = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
            # L'estensione e' facoltativa: la pedaliera manda il nome del preset
            # come appare in combo ("vox_clean"), senza ".json". Pretenderla
            # rendeva Esporta una funzione che rispondeva sempre 400.
            raw_name = (q.get("name", [""])[0] or "").strip()
            if raw_name and not raw_name.lower().endswith(".json"):
                raw_name += ".json"
            name = _preset_filename(raw_name)
            if not name:
                self._json({"error": "nome preset non valido"}, 400)
                return
            base = os.path.realpath(PRESET_DIR)
            fp = os.path.realpath(os.path.join(base, name))
            if os.path.dirname(fp) != base or not os.path.isfile(fp):
                self._json({"error": "preset '%s' non trovato" % name}, 404)
                return
            try:
                with open(fp, "rb") as f:
                    blob = f.read()
            except OSError as exc:
                self._json({"error": "lettura preset: %s" % exc}, 500)
                return
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(blob)))
            self.send_header("Content-Disposition",
                             'attachment; filename="%s"' % name)
            # Nessuna cache: l'URL e' sempre lo stesso (cambia solo il nome del
            # preset), e un client che riusa la risposta in cache puo' non
            # trattarla come download. Sintomo: "Esporta" a volte non scarica
            # niente, senza errore.
            self.send_header("Cache-Control", "no-store, must-revalidate")
            self.send_header("Pragma", "no-cache")
            self.end_headers()
            self.wfile.write(blob)
            return
        if path == "/api/presets/all":
            # Elenco completo per la gestione: include gli slot vuoti e dice
            # se il file esiste (un preset "orfano" non suona e va visto).
            try:
                slots = _read_slots()
                out = []
                for i, entry in enumerate(slots):
                    name = ""
                    if entry:
                        name = os.path.basename(entry)
                        if name.endswith(".json"):
                            name = name[:-5]
                    exists = bool(entry) and os.path.isfile(
                        os.path.join(ROOT, "config", entry))
                    out.append({"slot": i, "name": name, "missing": bool(entry) and not exists})
                self._json({"slots": out, "count": len(out), "empty": sum(1 for s_ in slots if not s_)})
            except Exception as exc:
                self._json({"error": str(exc)}, 500)
            return
        if self.path.startswith("/api/presets"):
            try:
                self._json(presets_list())
            except Exception as exc:
                self._json({"error": str(exc)}, 500)
            return
        if self.path.startswith("/api/state"):
            try:
                self._json(ctl(None))
            except Exception as exc:
                self._json({"error": str(exc)}, 503)
            return
        if self.path.startswith("/api/files"):
            q = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
            kind = q.get("kind", ["models"])[0]
            ext = ".nam" if kind == "models" else ".wav"
            d = os.path.join(ROOT, "models" if kind == "models" else "irs")
            files = sorted(f for f in os.listdir(d) if f.lower().endswith(ext)) if os.path.isdir(d) else []
            self._json({"files": files})
            return
        if self.path.split("?", 1)[0] == "/api/wifi/status":
            self._json(wifi_status())
            return
        if self.path.split("?", 1)[0] == "/api/wifi":
            self._json(wifi_config())
            return
        if self.path.startswith("/api/t3k/status"):
            cfg = t3k_cfg()
            # redirect_uri: e' il valore che va registrato sull'app TONE3000.
            # Mostrarlo evita il tirare a indovinare quando il login fallisce
            # con un errore di redirect.
            problem = t3k_client_problem(cfg)
            toks = cfg.get("tokens") or {}
            exp = float(toks.get("expires_at", 0) or 0)
            # "connected" = c'e' una sessione riutilizzabile, cioe' un access
            # token valido oppure un refresh token con cui rinnovarlo. Non
            # basta che il file contenga qualcosa: un access scaduto senza
            # refresh non e' una sessione.
            has_session = bool(toks.get("access_token") or toks.get("refresh_token"))
            info = {
                "configured": not problem,
                "problem": problem,
                "client_id": str(cfg.get("client_id") or ""),
                "connected": has_session,
                "expires_at": exp,
                "expires_in": int(exp - time.time()) if exp else None,
                "can_refresh": bool(toks.get("refresh_token")),
                "redirect_uri": t3k_redirect_uri(
                    self.headers.get("Host", ""), cfg),
                "redirect_override": bool(
                    os.environ.get("NAMZERO_T3K_REDIRECT")
                    or cfg.get("redirect_uri")),
            }
            self._json(info)
            return
        if self.path.startswith("/api/t3k/tone"):
            q = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
            try:
                tone_id = int(q.get("tone_id", ["0"])[0])
                tone = t3k_get("/api/v1/tones/%d?architecture=2" % tone_id)
                models = t3k_get("/api/v1/models?tone_id=%d&architecture=2" % tone_id)
                self._json({"ok": True, "tone": tone, "models": models.get("data", [])})
            except Exception as exc:
                self._json({"error": str(exc)}, 500)
            return
        if self.path.startswith("/t3k/start"):
            cfg = t3k_cfg()
            # Con un client_id non valido TONE3000 risponde "invalid_client /
            # Unknown client_id": sembra un errore dell'app, e non si capisce
            # che il problema e' la configurazione locale. Meglio dirlo qui.
            problem = t3k_client_problem(cfg)
            if problem:
                self._t3k_config_page(problem, cfg)
                return
            q = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
            # Tre ricerche distinte, come chiesto: testata, testata+cassa, IR.
            # I valori sono quelli del catalogo TONE3000 (docs API, parametro
            # `gears`): "amp" = solo testata, "amp-cab" = testata con cassa,
            # "ir" = impulsi (alias deprecato, per le IR si usa anche
            # format=ir). Si accettano anche i nomi espliciti head/ampcab per
            # rendere leggibile l'URL.
            gear = (q.get("gear", ["amp"])[0] or "amp").strip().lower()
            gears = {"head": "amp", "amp": "amp",
                     "ampcab": "amp-cab", "amp-cab": "amp-cab",
                     "ir": "ir"}.get(gear, "amp")
            redirect_uri = t3k_redirect_uri(self.headers.get("Host", ""), cfg)
            verifier = _b64u(secrets.token_bytes(32))
            challenge = _b64u(hashlib.sha256(verifier.encode()).digest())
            state = _b64u(secrets.token_bytes(16))
            _pending[state] = {"verifier": verifier, "redirect_uri": redirect_uri}
            params = {
                "client_id": cfg["client_id"],
                "redirect_uri": redirect_uri,
                "response_type": "code",
                "code_challenge": challenge,
                "code_challenge_method": "S256",
                "state": state,
                "prompt": "select_tone",
                "architecture": "2",
                "menubar": "true",
                "gears": gears,
            }
            # format restringe i modelli scaricabili: i nostri slot leggono
            # .nam per ampli/IR? No: le IR sono .wav. Con "nam" il catalogo con
            # gears=ir mostrerebbe cose non importabili, quindi si omette.
            if gears != "ir":
                params["format"] = "nam"
            self._redirect(T3K_API + "/api/v1/oauth/authorize?" + urllib.parse.urlencode(params))
            return
        if self.path.startswith("/t3k/callback"):
            q = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
            state = q.get("state", [""])[0]
            code = q.get("code", [""])[0]
            err = q.get("error", [""])[0]
            tone_id = q.get("tone_id", [""])[0]
            pending = _pending.pop(state, None)
            if err or not code or not pending:
                self._redirect("/settings.html?t3k=errore")
                return
            cfg = t3k_cfg()
            body = urllib.parse.urlencode({
                "grant_type": "authorization_code",
                "code": code,
                "code_verifier": pending["verifier"],
                "redirect_uri": pending["redirect_uri"],
                "client_id": cfg["client_id"],
            }).encode()
            try:
                _, raw, _ = _http("POST", T3K_API + "/api/v1/oauth/token", body,
                                  {"Content-Type": "application/x-www-form-urlencoded"})
                d = json.loads(raw)
                cfg["tokens"] = {"access_token": d["access_token"],
                                 "refresh_token": d.get("refresh_token", ""),
                                 "expires_at": time.time() + float(d.get("expires_in", 3600))}
                t3k_save(cfg)
            except Exception:
                self._redirect("/settings.html?t3k=errore")
                return
            self._redirect("/t3k.html?tone_id=%s" % tone_id if tone_id else "/settings.html?t3k=ok")
            return
        return super().do_GET()

    def do_POST(self):
        self._pick_instance()
        n = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(n) if n else b""
        try:
            if self.path.startswith("/api/cmd"):
                self._json(ctl(json.loads(body)))
                return
            if self.path.split("?", 1)[0] == "/api/audio":
                try:
                    data = json.loads(body or b"{}")
                except ValueError:
                    self._json({"error": "JSON non valido"}, 400)
                    return
                try:
                    cfg = _validate_audio(data, audio_config())
                except ValueError as exc:
                    self._json({"error": str(exc)}, 400)
                    return
                try:
                    _write_audio(cfg)
                except Exception as exc:
                    self._json({"error": "salvataggio presets.json: %s" % exc}, 500)
                    return
                result = _audio_reload(cfg)
                self._json({"ok": True, "audio": cfg, "rate": AUDIO_RATE,
                            **result})
                return
            if self.path.split("?", 1)[0] == "/api/nam":
                try:
                    data = json.loads(body or b"{}")
                except ValueError:
                    self._json({"error": "JSON non valido"}, 400)
                    return
                full = data.get("full") if isinstance(data, dict) else None
                if not isinstance(full, bool):
                    self._json({"error": "full deve essere true o false"}, 400)
                    return
                try:
                    _write_nam(full)
                except Exception as exc:
                    self._json({"error": "salvataggio presets.json: %s" % exc}, 500)
                    return
                # Il valore si legge all'avvio: senza reload il motore
                # continua a suonare col modello che ha gia' in memoria.
                ok, warn = _reload_engine()
                self._json({"ok": True, "full": full, "reloaded": ok,
                            "warning": "" if ok else warn})
                return
            if self.path.split("?", 1)[0] == "/api/files/delete":
                try:
                    data = json.loads(body or b"{}")
                except ValueError:
                    self._json({"error": "JSON non valido"}, 400)
                    return
                if not isinstance(data, dict):
                    self._json({"error": "JSON non valido"}, 400)
                    return
                payload, code = delete_file(data.get("kind"), data.get("name"),
                                            bool(data.get("force")))
                self._json(payload, code)
                return
            if self.path.split("?", 1)[0] == "/api/midi":
                try:
                    data = json.loads(body or b"{}")
                except ValueError:
                    self._json({"error": "JSON non valido"}, 400)
                    return
                patch = data.get("config", data)
                try:
                    patch = _validate_midi(patch)
                    _write_midi(patch)
                except ValueError as exc:
                    self._json({"error": str(exc)}, 400)
                    return
                result = _midi_reload()
                self._json({"ok": True, "saved": True,
                            "config": midi_config(), **result})
                return
            if self.path.startswith("/api/save"):
                self._json(ctl({"cmd": "save"}))
                return
            if self.path.startswith("/api/t3k/import"):
                data = json.loads(body)
                model_id = int(data.get("model_id", 0))
                if not model_id:
                    self._json({"error": "model_id mancante"}, 400)
                    return
                model = t3k_get("/api/v1/models/%d" % model_id)
                url = model.get("model_url", "")
                if not url.startswith("https://"):
                    self._json({"error": "model_url non valido"}, 400)
                    return
                tok = t3k_token()
                _, blob, _ = _http("GET", url, headers={"Authorization": "Bearer " + tok})
                if len(blob) > 100 * 1024 * 1024:
                    self._json({"error": "file troppo grande"}, 400)
                    return
                storage = urllib.parse.urlparse(url).path.rsplit("/", 1)[-1]
                ext = "." + storage.rsplit(".", 1)[-1] if "." in storage else ""
                kind = "irs" if (str(model.get("format", "")).lower() == "wav"
                                 or ext.lower() == ".wav") else "models"
                if kind == "models" and ext.lower() != ".nam":
                    ext = ".nam"
                raw_name = model.get("name") or ("t3k-%d" % model_id)
                name = "".join(c if c.isalnum() or c in "-_." else "-" for c in raw_name)
                name = name.strip("-.") + ext
                d = os.path.join(ROOT, kind)
                os.makedirs(d, exist_ok=True)
                with open(os.path.join(d, name), "wb") as f:
                    f.write(blob)
                self._json({"ok": True, "name": name, "kind": kind})
                return
            if self.path.startswith("/api/t3k/disconnect"):
                cfg = t3k_cfg()
                cfg["tokens"] = None
                t3k_save(cfg)
                self._json({"ok": True})
                return
            if self.path.split("?", 1)[0] == "/api/wifi":
                data = json.loads(body)
                current = wifi_config()
                clean = _clean_networks(data.get("networks",
                                                 current["networks"]))
                ap = current["ap"]
                if "ap" in data:
                    try:
                        ap = _clean_ap(data["ap"], current["ap"])
                    except ValueError as exc:
                        self._json({"error": str(exc)}, 400)
                        return
                cfg = {"networks": clean, "ap": ap}
                _write_wifi(cfg)
                self._json({"ok": True, "networks": clean, "ap": ap})
                return
            if self.path.split("?", 1)[0] == "/api/presets/create":
                # Crea un preset copiando quello attivo e lo mette SUBITO DOPO
                # di lui, non in fondo: la copia nasce accanto all'originale,
                # dove la si sta guardando, invece che a 20 slot di distanza.
                # Conseguenza da conoscere: gli slot successivi scalano di uno,
                # quindi i Program Change della G-Board (PC 0-7 = slot 0-7)
                # puntano a un preset diverso finche' non si riordina.
                try:
                    data = json.loads(body or b"{}")
                except ValueError:
                    data = {}
                base = _preset_slug(data.get("name") or "") or "preset"
                name = _unique_name(base)
                slots_now = _read_slots()

                # Quale preset si duplica: quello indicato dalla UI (`from`),
                # altrimenti quello che il motore sta suonando. Se nessuno dei
                # due e' valido si accoda: senza sorgente non c'e' un "dopo".
                active = data.get("from")
                if not (isinstance(active, int) and 0 <= active < len(slots_now)):
                    live = _active_slot()
                    active = live if (isinstance(live, int)
                                      and 0 <= live < len(slots_now)) else None

                src = None
                if active is not None and slots_now[active]:
                    cand = os.path.join(ROOT, "config", slots_now[active])
                    if os.path.isfile(cand):
                        src = cand
                    else:
                        # Il file citato non c'e': si crea lo stesso, ma senza
                        # copiare niente. Meglio dirlo che duplicare il vuoto
                        # facendo finta di aver copiato.
                        src = None

                try:
                    os.makedirs(PRESET_DIR, exist_ok=True)
                    if src:
                        shutil.copy2(src, _preset_file(name))
                    else:
                        with open(_preset_file(name), "w") as f:
                            json.dump({"version": 1, "name": name}, f, indent=2)
                            f.write("\n")
                except OSError as exc:
                    self._json({"error": "creazione non riuscita: %s" % exc}, 500)
                    return

                entry = "presets/%s.json" % name
                slots = list(slots_now)
                if active is None:
                    slots.append(entry)
                    new_index = len(slots) - 1
                else:
                    new_index = active + 1
                    slots.insert(new_index, entry)
                _write_slots(slots)
                boot_prima = _boot_id()
                ok, warn = _reload_engine()
                # Il reload ri-esegue sull'indice corrente, che dopo
                # l'inserimento puo' puntare a un altro preset. Si aspetta il
                # processo nuovo (ha la lista aggiornata) e solo allora lo si
                # sposta sul preset appena creato, verificando il file.
                moved = False
                if ok:
                    _wait_new_process(boot_prima)
                    moved = _goto_slot(new_index, entry)
                self._json({"ok": True, "name": name, "slot": new_index,
                            "after": active, "moved": moved, "reloaded": ok,
                            **({"warning": warn} if warn else {})})
                return
            if self.path.split("?", 1)[0] == "/api/presets/delete":
                # Cancella lo slot indicato e chiude il buco: gli slot
                # successivi scalano di uno. Il file non viene distrutto, viene
                # rinominato in .bak: una cancellazione per sbaglio si recupera
                # senza git.
                try:
                    data = json.loads(body or b"{}")
                    slot = int(data.get("slot"))
                except (ValueError, TypeError):
                    self._json({"error": "slot mancante o non valido"}, 400)
                    return
                slots = _read_slots()
                if not 0 <= slot < len(slots):
                    self._json({"error": "slot fuori elenco"}, 404)
                    return
                # Prima di modificare: cosa sta suonando il motore.
                active = _active_slot()
                active_entry = ""
                if active is not None and 0 <= active < len(slots):
                    active_entry = slots[active]
                entry = slots.pop(slot)
                moved = ""
                if entry:
                    f = os.path.join(ROOT, "config", entry)
                    if os.path.isfile(f):
                        moved = f + ".bak"
                        try:
                            os.replace(f, moved)
                        except OSError as exc:
                            self._json({"error": "cancellazione non riuscita: %s" % exc}, 500)
                            return
                _write_slots(slots)
                boot_prima = _boot_id()
                ok, warn = _reload_engine()
                # Il reload ri-esegue sull'indice vecchio: ora si riallinea al
                # preset che l'utente stava ascoltando (o al primo valido).
                _follow_active(active_entry, slots, boot_prima)
                self._json({"ok": True, "deleted": os.path.basename(entry) if entry else "",
                            "backup": os.path.basename(moved) if moved else "",
                            "remaining": len(slots), "reloaded": ok,
                            **({"warning": warn} if warn else {})})
                return
            if self.path.split("?", 1)[0] == "/api/presets/move":
                # Sposta uno slot (from -> to), traslando gli altri. Serve a
                # mettere i preset piu' usati sui primi 8, gli unici
                # raggiungibili con i Program Change della G-Board.
                try:
                    data = json.loads(body or b"{}")
                    src = int(data.get("from"))
                    dst = int(data.get("to"))
                except (ValueError, TypeError):
                    self._json({"error": "from/to mancanti o non validi"}, 400)
                    return
                slots = _read_slots()
                n = len(slots)
                if not (0 <= src < n and 0 <= dst < n):
                    self._json({"error": "indice fuori elenco (0..%d)" % (n - 1)}, 400)
                    return
                active = _active_slot()
                active_entry = slots[active] if (active is not None
                                                 and 0 <= active < n) else ""
                slots.insert(dst, slots.pop(src))
                _write_slots(slots)
                boot_prima = _boot_id()
                ok, warn = _reload_engine()
                _follow_active(active_entry, slots, boot_prima)
                self._json({"ok": True, "from": src, "to": dst,
                            "reloaded": ok, **({"warning": warn} if warn else {})})
                return
            if self.path.split("?", 1)[0] == "/api/presets/rename":
                # Rinomina il file dello slot. Il nome e' normalizzato come
                # nella UI (lettere, cifre, - e _), e il riferimento in slots
                # viene aggiornato insieme: se i due divergessero, il preset
                # sparirebbe dall'elenco.
                try:
                    data = json.loads(body or b"{}")
                    slot = int(data.get("slot"))
                except (ValueError, TypeError):
                    self._json({"error": "slot mancante o non valido"}, 400)
                    return
                new = _preset_slug(data.get("name") or "")
                if not new:
                    self._json({"error": "nome non valido: usa lettere, cifre, - e _"}, 400)
                    return
                slots = _read_slots()
                if not 0 <= slot < len(slots) or not slots[slot]:
                    self._json({"error": "slot vuoto o inesistente"}, 404)
                    return
                old_path = os.path.join(ROOT, "config", slots[slot])
                old_name = os.path.basename(slots[slot])[:-5]
                if old_name == new:
                    self._json({"ok": True, "name": new, "unchanged": True})
                    return
                if os.path.exists(_preset_file(new)):
                    self._json({"error": "esiste gia' un preset '%s'" % new}, 409)
                    return
                try:
                    os.replace(old_path, _preset_file(new))
                except OSError as exc:
                    self._json({"error": "rinomina non riuscita: %s" % exc}, 500)
                    return
                slots[slot] = "presets/%s.json" % new
                _write_slots(slots)
                ok, warn = _reload_engine()
                self._json({"ok": True, "name": new, "slot": slot,
                            "reloaded": ok, **({"warning": warn} if warn else {})})
                return
            if self.path.split("?", 1)[0] == "/api/presets/upload":
                name = _preset_filename(self.headers.get("X-Filename", ""))
                if not name:
                    self._json({"error": "serve un file .json con nome semplice"}, 400)
                    return
                try:
                    data = json.loads(body)
                except ValueError:
                    self._json({"error": "JSON non valido"}, 400)
                    return
                if not isinstance(data, dict):
                    self._json({"error": "il preset deve essere un oggetto JSON"}, 400)
                    return
                q = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
                overwrite = q.get("overwrite", ["0"])[0] in ("1", "true", "yes")
                os.makedirs(PRESET_DIR, exist_ok=True)
                dest = os.path.join(PRESET_DIR, name)
                existed = os.path.exists(dest)
                if existed and not overwrite:
                    self._json({"error": "preset '%s' esiste gia'" % name}, 409)
                    return
                # Backup del file che si sta per sovrascrivere: l'import e'
                # distruttivo (il nome del file di destinazione e' quello del
                # preset, non quello del file scelto), quindi si deve poter
                # tornare indietro senza git.
                if existed:
                    _backup_file(dest)
                tmp = "%s.%s.tmp" % (dest, secrets.token_hex(4))
                try:
                    with open(tmp, "w") as f:
                        json.dump(data, f, indent=2)
                        f.write("\n")
                    os.replace(tmp, dest)
                finally:
                    if os.path.exists(tmp):
                        os.remove(tmp)
                result = {"ok": True, "name": name, "replaced": existed}
                # Il motore legge un preset UNA VOLTA all'avvio: se quello
                # importato e' anche il preset in riproduzione, senza reload
                # continuerebbe a suonare quello vecchio (rimasto in memoria) e
                # l'import sembrerebbe non aver fatto nulla. Si ricarica solo in
                # quel caso: un re-exec costa ~300 ms e non va sprecato quando
                # il preset importato non e' quello attivo.
                try:
                    state = ctl(None) or {}
                    active = state.get("slot")
                    target_slots = [p["slot"] for p in presets_list()
                                    if p["name"] == name[:-5]]
                    if active is not None and active in target_slots:
                        ctl({"cmd": "reload"})
                        result["reloaded"] = True
                    else:
                        result["reloaded"] = False
                except Exception as exc:
                    result["reloaded"] = False
                    result["warning"] = (
                        "motore non raggiungibile (%s): il file e' salvato, "
                        "sara' usato al prossimo avvio" % exc)
                self._json(result)
                return
            if self.path.startswith("/api/upload"):
                name = os.path.basename(self.headers.get("X-Filename", ""))
                q = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
                kind = q.get("kind", ["models"])[0]
                ext = ".nam" if kind == "models" else ".wav"
                if not name or ".." in name or not name.lower().endswith(ext):
                    self._json({"error": "serve un file %s" % ext}, 400)
                    return
                d = os.path.join(ROOT, "models" if kind == "models" else "irs")
                os.makedirs(d, exist_ok=True)
                with open(os.path.join(d, name), "wb") as f:
                    f.write(body)
                self._json({"ok": True, "name": name})
                return
        except Exception as exc:
            self._json({"error": str(exc)}, 500)
            return
        self._json({"error": "unknown"}, 404)


class Server(http.server.ThreadingHTTPServer):
    allow_reuse_address = True


if __name__ == "__main__":
    # Su Windows l'app e' desktop: nessuno deve raggiungerla dalla rete, e un
    # bind su 0.0.0.0 fa comparire il firewall di Windows al primo avvio. Su
    # Linux/macOS il pacchetto e' un servizio e la UI si apre anche da un
    # altro dispositivo, quindi resta 0.0.0.0 come prima. NAMZERO_WEB_BIND
    # permette di forzare l'uno o l'altro.
    bind = os.environ.get("NAMZERO_WEB_BIND") or ("127.0.0.1" if _IS_WIN else "0.0.0.0")
    print("namzero-web su http://%s:%d" % (bind, PORT), flush=True)
    # Quando il server e' figlio del plugin (webview incorporata), esce da
    # solo se il processo padre muore: il pipe di stdin si chiude e il thread
    # lo legge come EOF. Evita server orfani che tengono le porte.
    if os.environ.get("NAMZERO_EXIT_ON_STDIN_CLOSE") == "1":
        def _stdin_watch():
            try:
                while True:
                    if not sys.stdin.buffer.read(1):
                        break
            except Exception:
                pass
            os._exit(0)
        threading.Thread(target=_stdin_watch, daemon=True).start()
    _start_gui_manager()
    Server((bind, PORT), Handler).serve_forever()
