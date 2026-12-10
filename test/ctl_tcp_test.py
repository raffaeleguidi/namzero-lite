#!/usr/bin/env python3
"""Test del canale di controllo via TCP loopback (web/server.py + file-porta).

Perche' esiste: su Windows il Python ufficiale non espone socket.AF_UNIX
(CPython compila _socket con _WIN32_WINNT=Win8), quindi la UI non poteva
comandare il motore nemmeno su Windows 10 1803+. Il canale e' passato a TCP su
127.0.0.1 con porta effimera, comunicata da un file in %TEMP% / /tmp.

Il test non ha bisogno di Windows ne' del motore vero: avvia un finto motore
TCP in un thread e verifica che server.py legga il file-porta, si connetta e
parli il protocollo a righe JSON. Copre anche i casi in cui il file manca o e'
sporco, che sul campo sono il re-exec del motore e un file residuo.

Uso:  python3 test/ctl_tcp_test.py
"""
import importlib.util
import json
import os
import socket
import tempfile
import threading
import time

QUI = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(QUI)
SERVER = os.path.join(REPO, "web", "server.py")

falliti = []
verifiche = 0


def check(nome, condizione, dettaglio=""):
    global verifiche
    verifiche += 1
    if condizione:
        print("  ok   %s" % nome)
    else:
        print("  FAIL %s %s" % (nome, dettaglio))
        falliti.append(nome)


class FintoMotore:
    """Accetta connessioni e risponde a ogni riga con una riga di stato."""

    def __init__(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        # Il motore vuole 127.0.0.1: se qui finisse su un'altra interfaccia il
        # test non proverebbe niente.
        self.host, self.port = self.sock.getsockname()
        self.sock.listen(8)
        self.ricevuto = []
        self._stop = False
        self._t = threading.Thread(target=self._gira, daemon=True)

    def avvia(self):
        self._t.start()
        return self

    def _gira(self):
        self.sock.settimeout(0.2)
        while not self._stop:
            try:
                conn, _ = self.sock.accept()
            except (socket.timeout, OSError):
                continue
            with conn:
                conn.settimeout(2.0)
                f = conn.makefile("rwb")
                while not self._stop:
                    riga = f.readline()
                    if not riga:
                        break
                    self.ricevuto.append(riga.decode().strip())
                    f.write(b'{"ok":true,"n":%d}\n' % len(self.ricevuto))
                    f.flush()

    def chiudi(self):
        self._stop = True
        try:
            self.sock.close()
        except OSError:
            pass
        self._t.join(timeout=2.0)


def carica_server(root, port_file):
    os.environ["NAMZERO_ROOT"] = root
    os.environ["NAMZERO_CTL_PORT_FILE"] = port_file
    os.environ.pop("NAMZERO_CTL_SOCKET", None)
    spec = importlib.util.spec_from_file_location("nz_server_tcp", SERVER)
    modulo = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(modulo)
    return modulo


def scrivi_porta(path, valore):
    with open(path, "w", encoding="ascii") as f:
        f.write(str(valore) + "\n")


def main():
    root = tempfile.mkdtemp(prefix="namzero-ctl-tcp-")
    os.makedirs(os.path.join(root, "config"))
    port_file = os.path.join(root, "motore.port")

    motore = FintoMotore().avvia()
    try:
        scrivi_porta(port_file, motore.port)
        m = carica_server(root, port_file)

        print("endpoint")
        famiglia, indirizzo = m._ctl_endpoint()
        check("la famiglia e' AF_INET", famiglia == socket.AF_INET, famiglia)
        check("l'indirizzo e' loopback sulla porta del motore",
              indirizzo == ("127.0.0.1", motore.port), indirizzo)

        print("richiesta")
        stato = m.ctl({"cmd": "state"})
        # _ctl_once manda il comando e poi chiede lo stato sulla STESSA
        # connessione: il motore riceve due righe e la risposta che conta e'
        # l'ultima (il finto motore numera le righe ricevute).
        check("ctl() risponde sul canale TCP",
              stato.get("ok") is True and stato.get("n") == 2, stato)
        check("il motore ha ricevuto il comando",
              motore.ricevuto and json.loads(motore.ricevuto[0]) == {"cmd": "state"},
              motore.ricevuto)
        check("e poi la richiesta di stato",
              len(motore.ricevuto) == 2
              and json.loads(motore.ricevuto[1]) == {"cmd": "state"},
              motore.ricevuto)

        # Seconda richiesta: ogni comando apre una connessione nuova, come fa
        # la UI. Se il listener fosse chiuso dopo la prima, qui si vedrebbe.
        stato2 = m.ctl({"cmd": "state"})
        check("una seconda richiesta funziona", stato2.get("ok") is True, stato2)

        print("il file-porta si rilegge a ogni connessione")
        # Il re-exec del motore cambia porta: la UI non deve restare appesa a
        # quella vecchia.
        motore.chiudi()
        secondo = FintoMotore().avvia()
        try:
            scrivi_porta(port_file, secondo.port)
            famiglia2, indirizzo2 = m._ctl_endpoint()
            check("l'endpoint segue la nuova porta",
                  indirizzo2 == ("127.0.0.1", secondo.port), indirizzo2)
            check("e la nuova porta parla", m.ctl(None).get("ok") is True)
        finally:
            secondo.chiudi()

        print("casi rotti")
        os.remove(port_file)
        try:
            m._ctl_endpoint()
            check("file mancante: errore", False, "nessuna eccezione")
        except OSError as exc:
            check("file mancante: errore chiaro",
                  "file-porta" in str(exc), str(exc))

        scrivi_porta(port_file, "non-un-numero")
        try:
            m._ctl_endpoint()
            check("contenuto sporco: errore", False, "nessuna eccezione")
        except OSError as exc:
            check("contenuto sporco: errore chiaro",
                  "illeggibile" in str(exc), str(exc))

        scrivi_porta(port_file, 70000)
        try:
            m._ctl_endpoint()
            check("porta fuori range: errore", False, "nessuna eccezione")
        except OSError as exc:
            check("porta fuori range: errore chiaro",
                  "non valida" in str(exc), str(exc))
    finally:
        motore.chiudi()

    if falliti:
        print("\n%d controlli falliti: %s" % (len(falliti), ", ".join(falliti)))
        return 1
    print("\n%d controlli, tutti passano" % verifiche)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
