#!/usr/bin/env python3
"""Launcher del pacchetto portabile Windows di namzero-lite.

Differenza dal launcher installato (namzero-lite-win.py)
--------------------------------------------------------
Quello e' pensato per un'installazione per-utente: config e dati stanno in
%APPDATA% / %LOCALAPPDATA%, la finestra e' WebView2. Questo invece e' per il
pacchetto autoconsistente (cartella o chiavetta USB, niente installazione):

    <cartella>\\
        namzero-lite.exe     motore
        web\\                UI
        config\\             config di fabbrica (audio.device = default)
        models\\  irs\\        modelli e IR di fabbrica
        python\\             Python embeddable (solo stdlib, niente pip)
        namzero-lite.bat     questo launcher

Tutto vive dentro la cartella: il motore apre "config/presets.json" relativo
alla cwd, quindi si imposta cwd = cartella e non si tocca nulla fuori. E'
quello che rende il pacchetto portabile davvero: la stessa cartella su un
altro PC riparte con i preset che ci sono dentro.

Cosa fa
-------
1. avvia il motore (figlio, cwd = cartella);
2. avvia `web/server.py` con il Python del pacchetto (figlio);
3. aspetta che /api/state risponda, poi apre il browser di sistema;
4. resta vivo finche' il motore gira; alla chiusura termina il web server.

Se il motore non parte (device audio assente, file mancante) NON si esce in
silenzio: resta vivo, mostra la pagina d'errore della UI e scrive tutto in
`namzero-lite.log` accanto all'exe. E' la stessa regola del motore su Linux e
macOS: un problema di configurazione non deve trasformarsi in "non succede
niente".

Processi orfani
---------------
Su Windows un figlio sopravvive al padre se il padre viene ucciso. Qui i figli
sono assegnati a un Job Object con JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE: quando
questo processo muore (anche con la X della console), il job si chiude e i
figli muoiono con lui. Senza, resterebbe un motore che tiene il lock e il
device audio, e il lancio successivo direbbe "gia' in esecuzione".
"""

from __future__ import annotations

import argparse
import ctypes
import os
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
import webbrowser

ROOT = os.path.dirname(os.path.abspath(__file__))
ENGINE = os.path.join(ROOT, "namzero-lite.exe" if os.name == "nt" else "namzero-lite")
WEB_SERVER = os.path.join(ROOT, "web", "server.py")
LOG = os.path.join(ROOT, "namzero-lite.log")
DEFAULT_PORT = 8080


class KillJob:
    """Job Object che uccide i figli quando questo processo termina."""

    def __init__(self) -> None:
        self.handle = None
        if os.name != "nt":
            return
        try:
            k32 = ctypes.WinDLL("kernel32", use_last_error=True)
            k32.CreateJobObjectW.restype = ctypes.c_void_p
            job = k32.CreateJobObjectW(None, None)
            if not job:
                return
            # JOBOBJECT_EXTENDED_LIMIT_INFORMATION: il campo che conta e'
            # LimitFlags a offset 16 (x64), con KILL_ON_JOB_CLOSE = 0x2000.
            info = ctypes.create_string_buffer(144)
            ctypes.memset(info, 0, 144)
            ctypes.c_uint32.from_buffer(info, 16).value = 0x2000
            if not k32.SetInformationJobObject(job, 9, info, 144):  # 9 = ExtendedLimit
                k32.CloseHandle(ctypes.c_void_p(job))
                return
            self.handle = job
            self._k32 = k32
        except Exception:
            self.handle = None

    def assign(self, proc: subprocess.Popen) -> None:
        if self.handle is None or os.name != "nt":
            return
        try:
            self._k32.AssignProcessToJobObject(
                ctypes.c_void_p(self.handle),
                ctypes.c_void_p(int(proc._handle)),  # type: ignore[attr-defined]
            )
        except Exception:
            pass


def free_port(start: int) -> int:
    for port in range(start, start + 40):
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            try:
                s.bind(("127.0.0.1", port))
            except OSError:
                continue
            return port
    return start


def wait_http(port: int, timeout: float) -> bool:
    """Attende che il web server risponda.

    Basta una risposta HTTP qualunque, anche 503: significa che il server e'
    su e la pagina si apre. Un motore in modalita' offline (device audio
    assente) risponde 503 a /api/state, ma la UI deve comparire lo stesso --
    e' l'unico posto da cui correggere la config.
    """
    deadline = time.time() + timeout
    url = "http://127.0.0.1:%d/api/state" % port
    while time.time() < deadline:
        try:
            with urllib.request.urlopen(url, timeout=1) as r:
                return True
        except urllib.error.HTTPError:
            return True   # il server c'e', la risposta la gestisce la UI
        except (urllib.error.URLError, OSError):
            time.sleep(0.15)
    return False


def main() -> int:
    ap = argparse.ArgumentParser(description="namzero-lite portabile (Windows)")
    ap.add_argument("--port", type=int, default=DEFAULT_PORT)
    ap.add_argument("--no-browser", action="store_true",
                    help="non aprire il browser (per script o prove)")
    ap.add_argument("--seconds", type=float, default=0.0,
                    help="esci dopo N secondi (prova automatica)")
    args = ap.parse_args()

    if not os.path.exists(ENGINE):
        print("motore mancante: %s" % ENGINE, file=sys.stderr)
        return 2
    if not os.path.exists(WEB_SERVER):
        print("web server mancante: %s" % WEB_SERVER, file=sys.stderr)
        return 2

    port = free_port(args.port)
    env = dict(os.environ)
    env["NAMZERO_ROOT"] = ROOT
    env["NAMZERO_WEB_PORT"] = str(port)
    env["PYTHONUNBUFFERED"] = "1"

    job = KillJob()
    log = open(LOG, "a", encoding="utf-8", errors="replace")
    log.write("\n=== %s avvio (porta %d) ===\n" % (time.strftime("%Y-%m-%d %H:%M:%S"), port))
    log.flush()

    children: list[subprocess.Popen] = []
    flags = 0
    if os.name == "nt":
        flags = subprocess.CREATE_NO_WINDOW
    try:
        engine = subprocess.Popen([ENGINE], cwd=ROOT, env=env,
                                  stdout=log, stderr=subprocess.STDOUT, creationflags=flags)
        job.assign(engine)
        children.append(engine)

        server = subprocess.Popen([sys.executable, WEB_SERVER], cwd=ROOT, env=env,
                                  stdout=log, stderr=subprocess.STDOUT, creationflags=flags)
        job.assign(server)
        children.append(server)

        if wait_http(port, 8.0):
            url = "http://127.0.0.1:%d/" % port
            print("namzero-lite: %s" % url)
            if not args.no_browser:
                webbrowser.open(url)
        else:
            print("namzero-lite: la UI non risponde ancora; vedi %s" % LOG,
                  file=sys.stderr)

        started = time.time()
        while True:
            if args.seconds and time.time() - started >= args.seconds:
                break
            if engine.poll() is not None:
                print("namzero-lite: il motore e' uscito (%s); vedi %s"
                      % (engine.returncode, LOG), file=sys.stderr)
                # La UI resta raggiungibile per correggere la config: non si
                # chiude il server, si aspetta l'utente (o --seconds).
                if not args.seconds:
                    time.sleep(3600)
                    break
                break
            time.sleep(0.25)
    except KeyboardInterrupt:
        pass
    finally:
        for p in children:
            if p.poll() is None:
                p.terminate()
        for p in children:
            try:
                p.wait(timeout=4)
            except subprocess.TimeoutExpired:
                p.kill()
        log.write("=== chiusura ===\n")
        log.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
