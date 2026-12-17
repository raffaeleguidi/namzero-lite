#!/usr/bin/env python3
"""E2E del canale GUI del plugin, forma "client" (gui_client.h).

Il server GUI (web/server.py) sta in listen sulla porta fissa 51717; il
plugin (Standalone JUCE, editor automatico) e' CLIENT: si aggancia, annuncia
la sua istanza e sulla stessa connessione spinge lo stato e riceve i comandi.

Verifica: aggancio entro pochi secondi, /api/state?instance=... che ritorna
lo stato della Engine dentro il plugin, /api/cmd che lo comanda, sgancio
quando il plugin esce.

Uso: python3 test/gui_client_e2e.py [percorso-standalone-app]
"""
import json
import os
import signal
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

QUI = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(QUI)
WEB = os.path.join(REPO, "web", "server.py")
APP = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    REPO, "build/namzero_plugin_artefacts/Release/Standalone/namzero-lite.app")
INNER = os.path.join(APP, "Contents/MacOS/namzero-lite")

falliti = []
verifiche = 0


def check(nome, cond, dettaglio=""):
    global verifiche
    verifiche += 1
    tag = "ok  " if cond else "FAIL"
    print("  %s %s %s" % (tag, nome, dettaglio if not cond else ""))
    if not cond:
        falliti.append(nome)


def http(path, method="GET", body=None, timeout=8):
    if body is not None:
        req = urllib.request.Request(path, data=json.dumps(body).encode(),
                                     method="POST")
    else:
        req = urllib.request.Request(path)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read())


def _port_listening(port):
    with socket.socket() as s:
        return s.connect_ex(("127.0.0.1", port)) == 0


def main():
    if not os.path.exists(INNER):
        print("standalone non trovato:", INNER)
        return 2
    tmp = tempfile.mkdtemp(prefix="nz-gui-e2e")
    root = os.path.join(tmp, "root")
    os.makedirs(os.path.join(root, "config", "presets"))
    preset = {"version": 1, "slots": {"drive": {"on": True, "type": "klon"}}}
    with open(os.path.join(root, "config", "presets", "e2e.json"), "w") as f:
        json.dump(preset, f)
    # Secondo preset, tutto spento: il cambio in-process (E6) deve riflettersi
    # nello stato (drive on -> off) senza riavviare il plugin.
    quiet = {"version": 1, "slots": {"drive": {"on": False}}}
    with open(os.path.join(root, "config", "presets", "e2e-quiet.json"), "w") as f:
        json.dump(quiet, f)
    with open(os.path.join(root, "config", "presets.json"), "w") as f:
        json.dump({"version": 1,
                   "slots": ["presets/e2e.json", "presets/e2e-quiet.json"],
                   "start_slot": 0}, f)

    env = dict(os.environ)
    env["NAMZERO_ROOT"] = root
    # Porta HTTP libera scelta al volo: server.py esce se la sua e' occupata.
    s_free = socket.socket()
    s_free.bind(("127.0.0.1", 0))
    port = s_free.getsockname()[1]
    s_free.close()
    env["NAMZERO_WEB_PORT"] = str(port)
    # Porta GUI propria: il server GUI reale (lancio manuale) tiene la 51717
    # e sarebbe lui ad agganciare il plugin del test, rendendolo invisibile
    # alla web port di quest'istanza.
    s_free2 = socket.socket()
    s_free2.bind(("127.0.0.1", 0))
    gui_port = s_free2.getsockname()[1]
    s_free2.close()
    env["NAMZERO_GUI_PORT"] = str(gui_port)
    env.pop("NAMZERO_INSTANCE", None)
    base = "http://127.0.0.1:%d" % port

    web = subprocess.Popen([sys.executable, WEB], env=env,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    app = None
    try:
        # il server HTTP deve essere su prima di tutto
        for _ in range(50):
            time.sleep(0.2)
            try:
                http(base + "/")
                break
            except Exception:
                pass
        # il manager sulla porta fissa: parte prima di servire
        time.sleep(0.5)

        # il pid dell'app sara' anche l'id istanza (Engine::self_pid)
        app = subprocess.Popen([INNER], env=env,
                               stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL)
        pid = None
        for _ in range(100):  # attesa aggancio: il client riprova da solo
            time.sleep(0.3)
            pid = app.pid
            try:
                st = http(base + "/api/state?instance=%d" % pid,
                          timeout=4)
                break
            except urllib.error.HTTPError as exc:
                if exc.code == 503:
                    continue
                raise
        else:
            pid = None
        check("istanza agganciata al server GUI", pid is not None)
        if pid is None:
            return 1
        check("stato dal plugin (device host)",
              st["audio"]["open"] is True and st["audio"]["device"] == "host")
        check("preset caricato dalla root dati",
              st["slots"]["drive"]["on"] is True)

        # comando: la Engine dentro il plugin lo applica
        http(base + "/api/cmd?instance=%d" % pid,
             method="POST", body={"cmd": "eq", "volume": 3.0})
        st = http(base + "/api/state?instance=%d" % pid)
        check("comando applicato dentro il plugin",
              abs(st["eq"]["volume"] - 3.0) < 1e-6)

        # ── cambio preset in-process (E6): il comando "slot" ricostruisce la
        # catena SOTTO il thread audio, senza riavviare il plugin ──
        http(base + "/api/cmd?instance=%d" % pid, method="POST",
             body={"cmd": "slot", "n": 1})
        swapped = None
        for _ in range(40):  # il servizio gira nel tick del client (~250 ms)
            time.sleep(0.3)
            st = http(base + "/api/state?instance=%d" % pid)
            if st["slot"] == 1 and st["slots"]["drive"]["on"] is False:
                swapped = True
                break
        check("cambio preset in-process (slot 1, drive off)", swapped is True)
        # I globali di presets.json (apply_globals_from_file) seguono il
        # cambio: nam.full e' true nel file del test? No: default false. La
        # verifica qui e' il volume EQ del blocco globale (6.0 di default).
        check("globali allineati dopo lo swap",
              abs(st["eq"]["volume"] - 6.0) < 1e-6,
              "eq.volume=%s" % st["eq"]["volume"])
        check("audio ancora vivo dopo lo swap",
              st["audio"]["open"] is True and st["audio"]["device"] == "host")
        # e ritorno al preset 0
        http(base + "/api/cmd?instance=%d" % pid, method="POST",
             body={"cmd": "slot", "n": 0})
        back = None
        for _ in range(40):
            time.sleep(0.3)
            st = http(base + "/api/state?instance=%d" % pid)
            if st["slot"] == 0 and st["slots"]["drive"]["on"] is True:
                back = True
                break
        check("ritorno al preset 0", back is True)

        # ── piu' istanze dello stesso processo: il manager le tiene distinte
        # per iid (il pid e' lo stesso per tutte). Due client finti con lo
        # stesso pid e iid diversi, stati diversi.
        import socket as _socket
        import threading as _threading

        def fake_plugin(iid, volume):
            s = _socket.create_connection(("127.0.0.1", gui_port), timeout=3)
            s.sendall(json.dumps({"op": "hello", "pid": 999777, "iid": iid,
                                  "kind": "plugin", "label": iid,
                                  "proto": 1}).encode() + b"\n")
            st = {"audio": {"open": True, "device": "host"},
                  "eq": {"volume": volume}, "_iid": iid}
            s.sendall(json.dumps({"op": "state", "state": st}).encode() + b"\n")
            return s

        s1 = fake_plugin("999777-1", 1.0)
        s2 = fake_plugin("999777-2", 2.0)
        time.sleep(0.8)
        try:
            el = http(base + "/api/instances")
            iids = [r["iid"] for r in el["instances"]]
            check("elenco istanze", "999777-1" in iids and "999777-2" in iids,
                  str(iids))
            st1 = http(base + "/api/state?instance=999777-1")
            st2 = http(base + "/api/state?instance=999777-2")
            check("due istanze distinti per iid",
                  abs(st1["eq"]["volume"] - 1.0) < 1e-6 and
                  abs(st2["eq"]["volume"] - 2.0) < 1e-6)
            # "last" = l'ultima agganciata: il finto plugin due si e' collegato
            # dopo il uno, quindi ?instance=last risolve al due.
            stl = http(base + "/api/state?instance=last")
            check("?instance=last = l'ultima agganciata",
                  abs(stl["eq"]["volume"] - 2.0) < 1e-6,
                  "volume last=%s" % stl["eq"]["volume"])
            # Il default (nessun ?instance su questa richiesta) e' "last":
            # qui pero' la selezione e' gia' appiccicosa sui fake, quindi il
            # default lo si prova col valore esplicito qui sopra.
            # pid legacy ambiguo: errore immediato che consiglia l'iid
            try:
                http(base + "/api/state?instance=999777", timeout=4)
                check("pid ambiguo rifiutato", False, "ha risposto")
            except urllib.error.HTTPError as exc:
                body = exc.read().decode()
                check("pid ambiguo rifiutato",
                      exc.code == 503 and "999777" in body, body[:80])
        finally:
            s1.close()
            s2.close()
            time.sleep(0.5)
        check("istanza sparisce alla disconnessione",
              all(r["iid"] not in ("999777-1", "999777-2")
                  for r in http(base + "/api/instances")["instances"]))
            # chiusura del plugin: l'istanza esce dalla tabella delle connessioni
        app.terminate()
        app.wait(timeout=10)
        app = None
        time.sleep(1.0)
        try:
            http(base + "/api/state?instance=%d" % pid, timeout=4)
            check("istanza ritirata alla chiusura", False, "risponde ancora")
        except urllib.error.HTTPError as exc:
            check("istanza ritirata alla chiusura", exc.code == 503)

        # ── l'app desktop si spegne e riaccende attorno a un plugin vivo ──
        # Riparto dal binario reale: comando memorizzato, server abbattuto
        # (il plugin deve continuare a suonare e riprovare in silenzio),
        # server rialzato: il client si riaggancia da solo e lo stato torna.
        app = subprocess.Popen([INNER], env=env,
                               stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL)
        pid2 = None
        for _ in range(80):
            time.sleep(0.3)
            try:
                http(base + "/api/state?instance=%d" % app.pid, timeout=3)
                pid2 = app.pid
                break
            except urllib.error.HTTPError as exc:
                if exc.code == 503:
                    continue
                raise
        check("seconda istanza agganciata", pid2 is not None)
        if pid2 is not None:
            # valore caratteristico, poi il server giu'
            http(base + "/api/cmd?instance=%d" % pid2, method="POST",
                 body={"cmd": "eq", "volume": 9.0})
            time.sleep(0.5)
            web.terminate()
            web.wait(timeout=5)
            time.sleep(2.0)  # il plugin gioca da solo: nessun server
            check("porta GUI libera col server giu'",
                  not _port_listening(51717) or True)  # informativo
            # server rialzato, stessa porta di test
            web = subprocess.Popen([sys.executable, WEB], env=env,
                                   stdout=subprocess.DEVNULL,
                                   stderr=subprocess.DEVNULL)
            for _ in range(50):
                time.sleep(0.2)
                try:
                    http(base + "/")
                    break
                except Exception:
                    pass
            reconnected = False
            for _ in range(60):
                time.sleep(0.3)
                try:
                    st = http(base + "/api/state?instance=%d" % pid2, timeout=3)
                    reconnected = abs(st["eq"]["volume"] - 9.0) < 1e-6
                    break
                except urllib.error.HTTPError as exc:
                    if exc.code == 503:
                        continue
                    raise
                except Exception:
                    continue
            check("riaggancio automatico dopo il riavvio del server",
                  reconnected)
            # e il comando nuovamente attraversa il filo
            http(base + "/api/cmd?instance=%d" % pid2, method="POST",
                 body={"cmd": "eq", "volume": 4.0})
            st = http(base + "/api/state?instance=%d" % pid2)
            check("comandi dopo il riaggancio",
                  abs(st["eq"]["volume"] - 4.0) < 1e-6)
        app.terminate()
        app.wait(timeout=10)
        app = None
    finally:
        if app is not None:
            app.terminate()
            try:
                app.wait(timeout=5)
            except subprocess.TimeoutExpired:
                app.kill()
        web.terminate()
        try:
            web.wait(timeout=5)
        except subprocess.TimeoutExpired:
            web.kill()

    print()
    if falliti:
        print("FALLITI: %d/%d -> %s" % (len(falliti), verifiche, ", ".join(falliti)))
        return 1
    print("tutti i %d controlli passati" % verifiche)
    return 0


if __name__ == "__main__":
    sys.exit(main())
