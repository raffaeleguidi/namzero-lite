#!/usr/bin/env python3
"""Protocollo di controllo end-to-end: motore vero (offline), socket vera.

Il motore parte senza device audio (hw:XTONE non esiste sull'host di test):
resta in modalita' offline per la web UI, che e' esattamente la strada che
interessa qui. Si verifica che il dispatcher estratto in Engine (E2 di
PIANO_PLUGIN.md) mantenga il protocollo: snapshot, comandi set/param/eq,
broadcast al cambiamento di stato, comandi sconosciuti non uccidono niente.

Uso:  python3 test/ctl_protocol_test.py <percorso-di-namzero-lite>
"""
import json
import os
import signal
import socket
import subprocess
import sys
import tempfile
import time

falliti = []
verifiche = 0


def check(nome, cond, dettaglio=""):
    global verifiche
    verifiche += 1
    tag = "ok  " if cond else "FAIL"
    print("  %s %s %s" % (tag, nome, dettaglio if not cond else ""))
    if not cond:
        falliti.append(nome)


def recv_json(sock, timeout_s):
    """Legge finche' c'e' almeno una riga completa e ritorna l'ultima JSON:
    col meter live lo snapshot cambia ogni ~50 ms, quindi un solo recv puo'
    contenere piu' snapshot."""
    sock.settimeout(timeout_s)
    buf = b""
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        try:
            chunk = sock.recv(65536)
        except socket.timeout:
            break
        if not chunk:
            break
        buf += chunk
        if buf.endswith(b"\n"):
            break
    righe = [r for r in buf.decode("utf-8", "replace").split("\n") if r.strip()]
    if not righe:
        raise TimeoutError("nessuno snapshot entro %.1f s" % timeout_s)
    return json.loads(righe[-1])


def main():
    if len(sys.argv) < 2:
        print("uso: ctl_protocol_test.py <namzero-lite>")
        return 2
    engine_bin = os.path.abspath(sys.argv[1])

    tmp = tempfile.mkdtemp(prefix="namzero-ctl-")
    lock = os.path.join(tmp, "test.lock")
    ctl = os.path.join(tmp, "ctl.sock")

    env = dict(os.environ)
    env["NAMZERO_LOCK"] = lock
    env["NAMZERO_CTL_SOCKET"] = ctl
    env.pop("NAMZERO_ROOT", None)
    errlog = open(os.path.join(tmp, "engine-stderr.log"), "wb")
    proc = subprocess.Popen([engine_bin], cwd=tmp, env=env,
                            stdout=subprocess.DEVNULL, stderr=errlog)
    try:
        # La socket arriva dopo il tentativo (fallito) di apertura device.
        deadline = time.time() + 20.0
        while time.time() < deadline and not os.path.exists(ctl):
            if proc.poll() is not None:
                print("  FAIL il motore e' uscito presto: rc=%s" % proc.returncode)
                return 1
            time.sleep(0.1)
        check("socket di controllo presente", os.path.exists(ctl))

        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.connect(ctl)

        # Il broadcast al collegamento: un client appena arrivato riceve lo
        # snapshot anche senza chiederlo (accettato -> broadcast).
        st = recv_json(s, 5.0)
        check("snapshot al collegamento", "slots" in st and "audio" in st)
        # Sul Mac il fallback "default" si apre; su una macchina senza device
        # resta offline: entrambe le strade sono lecite, conta la coerenza.
        check("stato audio coerente",
              isinstance(st["audio"]["open"], bool)
              and isinstance(st["audio"]["device"], str))

        # keepalive: non cambia niente e non rompe la connessione
        s.sendall(b'{"cmd":"ping"}\n')

        # set: accende il drive; il broadcast segue il cambiamento di stato
        s.sendall(b'{"cmd":"set","slot":"drive","on":true}\n')
        time.sleep(0.3)
        st2 = recv_json(s, 5.0)
        check("set drive on -> broadcast", st2["slots"]["drive"]["on"] is True)

        # param: manopola amount
        s.sendall(b'{"cmd":"param","slot":"drive","key":"amount","value":0.8}\n')
        time.sleep(0.3)
        st3 = recv_json(s, 5.0)
        check("param amount 0.8", abs(st3["slots"]["drive"]["amount"] - 0.8) < 1e-6)

        # eq volume: clamp e master gain ricalcolato
        s.sendall(b'{"cmd":"eq","volume":12.0}\n')
        time.sleep(0.3)
        st4 = recv_json(s, 5.0)
        check("eq volume 12", abs(st4["eq"]["volume"] - 12.0) < 1e-6)
        check("master_gain aggiornato", st4["master_gain"] > 1.0)

        # eq input trim: dB live + guadagno lineare
        s.sendall(b'{"cmd":"eq","input":-6.0}\n')
        time.sleep(0.3)
        st4b = recv_json(s, 5.0)
        check("eq input -6", abs(st4b["eq"]["input"] + 6.0) < 1e-6)
        check("input_gain aggiornato",
              abs(st4b["input_gain"] - 10 ** (-6.0 / 20.0)) < 1e-4)

        # comando sconosciuto: segnalato, non fatale
        s.sendall(b'{"cmd":"boh"}\n')
        time.sleep(0.2)
        s.sendall(b'{"cmd":"ping"}\n')
        time.sleep(0.2)
        s.sendall(b'{"cmd":"state"}\n')
        st5 = recv_json(s, 5.0)
        check("sopravvive a un comando sconosciuto", "slots" in st5)

        # il valore del drive e' sopravvissuto
        check("stato coerente dopo i comandi", st5["slots"]["drive"]["on"] is True)
        s.close()
    finally:
        proc.send_signal(signal.SIGTERM)
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        errlog.close()
        coda = open(os.path.join(tmp, "engine-stderr.log"), encoding="utf-8", errors="replace").read()
        righe = [r for r in coda.splitlines() if r][-12:]
        if righe:
            print("--- coda stderr motore ---")
            for r in righe:
                print("  |", r)

    print()
    if falliti:
        print("FALLITI: %d/%d -> %s" % (len(falliti), verifiche, ", ".join(falliti)))
        return 1
    print("tutti i %d controlli passati" % verifiche)
    return 0


if __name__ == "__main__":
    sys.exit(main())
