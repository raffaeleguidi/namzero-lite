#!/usr/bin/env python3
"""Front-end Windows di namzero-lite: finestra nativa WebView2 via pywebview.

Perche' e' corto
----------------
Come il gemello macOS (``packaging/macos/namzero-lite-mac.py``), questo file
non reinventa niente: config per-utente, copia degli asset, avvio del motore e
del web server, attesa della porta, chiusura ordinata dei figli stanno gia' in
``packaging/launcher/namzero-lite-gui.py``, che viene importato. Qui si
sostituisce solo il ciclo grafico: ``webview.start()`` al posto di
``Gtk.main()``, WebView2 al posto di WebKitGTK, un timer al posto di
``GLib.timeout_add``.

Le posizioni che questo file dichiara al modulo condiviso
----------------------------------------------------------
Il pacchetto installato (``%LOCALAPPDATA%\\Programs\\namzero-lite``) contiene:

    namzero-lite.exe            motore (eseguibile separato, non PyInstaller)
    web\\                        UI: gli stessi file del pacchetto Debian
    python\\                     this bundle: namzero-lite-win.exe + _internal\\
    models\\  irs-factory\\       factory copiata al primo avvio
    config\\                     factory della config, copiata al primo avvio
    VERSION

Il motore apre ``config/``, ``models/`` e ``irs/`` *relativi alla propria
working directory* (src/main.cpp): la cwd e' ``%LOCALAPPDATA%\\namzero``,
dove il launcher ricostruisce il layout per-utente con una giunzione NTFS
``config`` verso ``%APPDATA%\\namzero``. Il motivo e' nella docstring di
namzero-lite-gui.py: il programma sta in una directory dell'utente, i dati in
un'altra, e il motore deve vedere gli uni e gli altri come se fossero la
stessa radice.

Due ruoli, un solo eseguibile
-----------------------------
Windows non ha un python di sistema e PyInstaller non ne produce uno: non si
puo' lanciare ``web/server.py`` con un interprete. Il web server e' quindi lo
stesso exe con ``--web-server``, che importa ``web/server.py`` (stdlib pura) e
resta in ascolto su 127.0.0.1. E' un processo figlio come su Linux, con lo
stesso log e la stessa vita: se il launcher muore, muore con lui.

Cosa NON e' verificato
----------------------
Questo file e' stato scritto e compilato (sintassi) su macOS. Non e' mai stato
eseguito su Windows: pywebview, WebView2 e il comportamento di
``webview.start(func)`` da un eseguibile senza console sono la parte da
provare su una macchina Windows vera (WIN_PLAN.md §8).
"""

from __future__ import annotations

import importlib.util
import os
import signal
import sys
import threading
import time
import traceback

_HERE = os.path.dirname(os.path.abspath(__file__))
# Nome del file che l'utente vede: serve solo per i messaggi d'errore.
_PROG = "namzero-lite"

# MessageBox di Win32, usato quando non c'e' nessuna finestra da mostrare
# (fallimento prima di pywebview, oppure un exe senza console).
_MB_ICONERROR = 0x00000010
_MB_ICONWARNING = 0x00000030
_MB_ICONINFORMATION = 0x00000040


# ── percorso del bundle e del launcher condiviso ───────────────────────────


def _bundle_dir() -> str:
    """Dove stanno i file di supporto del bundle (``_internal`` se PyInstaller).

    In one-folder PyInstaller mette i dati in ``sys._MEIPASS``, che non e' la
    directory dell'eseguibile: cercare solo accanto a ``__file__`` non basta.
    """
    return getattr(sys, "_MEIPASS", _HERE)


def _app_dir() -> str:
    """Radice dell'installazione (quella che il launcher chiama APP_DIR).

    Congelato: l'exe sta in ``<radice>\\python\\namzero-lite-win.exe``, quindi
    due livelli sopra. Da sorgente: due livelli sopra questo file, cioe' la
    radice del checkout (packaging/windows/../..).
    """
    if getattr(sys, "frozen", False):
        return os.path.dirname(os.path.dirname(os.path.abspath(sys.executable)))
    env = os.environ.get("NAMZERO_APP_DIR", "").strip()
    if env:
        return env
    return os.path.abspath(os.path.join(_HERE, "..", ".."))


def _shared_launcher_path() -> str:
    """Trova namzero-lite-gui.py: nel bundle, accanto, o nel repo."""
    candidates = (
        os.path.join(_bundle_dir(), "namzero-lite-gui.py"),
        os.path.join(_HERE, "namzero-lite-gui.py"),
        os.path.join(_HERE, "..", "launcher", "namzero-lite-gui.py"),
    )
    for cand in candidates:
        cand = os.path.abspath(cand)
        if os.path.isfile(cand):
            return cand
    raise SystemExit(
        "%s: manca namzero-lite-gui.py nel pacchetto (cercato in %s)"
        % (_PROG, ", ".join(candidates))
    )


# NAMZERO_APP_DIR va impostata PRIMA di importare il modulo condiviso: lui
# calcola ENGINE, WEB_SERVER e i percorsi utente all'import. Congelati si
# sovrascrive sempre, perche' una variabile rimasta nell'ambiente punterebbe a
# un'installazione che non e' questa.
_APP_DIR = _app_dir()
if getattr(sys, "frozen", False) or not os.environ.get("NAMZERO_APP_DIR"):
    os.environ["NAMZERO_APP_DIR"] = _APP_DIR

_spec = importlib.util.spec_from_file_location(
    "namzero_gui", _shared_launcher_path())
if _spec is None or _spec.loader is None:  # pragma: no cover - bundle rotto
    raise SystemExit("%s: namzero-lite-gui.py non e' importabile" % _PROG)
gui = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(gui)


# ── utilita' di piattaforma ────────────────────────────────────────────────


def _message_box(text: str, title: str = _PROG, flags: int = _MB_ICONINFORMATION) -> None:
    """Messaggio all'utente senza dipendere da una finestra gia' aperta."""
    try:
        import ctypes

        ctypes.windll.user32.MessageBoxW(None, text, title, flags)
    except Exception:  # pragma: no cover - non deve mai far cadere l'uscita
        # Niente _write_err qui: se anche lei finisse in _message_box si
        # ricadrebbe in ricorsione. Si scrive sul descrittore di sistema.
        stream = getattr(sys, "__stderr__", None)
        try:
            if stream is not None:
                stream.write("%s: %s\n" % (title, text))
        except Exception:
            pass


def _write_err(text: str) -> None:
    stream = sys.stderr
    if stream is not None:
        try:
            stream.write(text)
            stream.flush()
            return
        except (OSError, ValueError):
            pass
    # Exe senza console: il messaggio finirebbe nel nulla.
    _message_box(text.strip(), flags=_MB_ICONERROR)


def _fix_std_streams() -> None:
    """Rimette sys.stdout/stderr sui descrittori ereditati, se sono None.

    Un eseguibile PyInstaller "senza console" li ha a None anche quando il
    padre ha rediretto gli handle su un file: http.server scrive su stderr a
    ogni richiesta (log_message) e senza questo esploderebbe al primo accesso.
    """
    for name, fd in (("stdout", 1), ("stderr", 2)):
        if getattr(sys, name) is not None:
            continue
        try:
            stream = os.fdopen(fd, "w", encoding="utf-8", errors="replace",
                               buffering=1)
        except OSError:
            try:
                stream = open(os.devnull, "w", encoding="utf-8")
            except OSError:  # pragma: no cover - non dovrebbe capitare
                stream = None
        if stream is not None:
            setattr(sys, name, stream)


# ── ruolo "web server" (figlio con --web-server) ───────────────────────────


def _run_web_server() -> int:
    """Importa web/server.py e resta in ascolto. E' il figlio, non il launcher.

    Si importa invece di eseguirlo come script perche' non esiste un python
    di sistema: l'unica cosa che sappiamo fare e' eseguire questo stesso
    modulo, e il web server e' stdlib pura.

    Il bind e' su 127.0.0.1 e non su 0.0.0.0 come nel pacchetto Debian: su un
    desktop la UI e' la finestra che abbiamo davanti, e un bind su tutte le
    interfacce fa comparire al primo avvio la richiesta di Windows Firewall.
    (La UI servita da 0.0.0.0 serve al Raspberry, non qui.)
    """
    _fix_std_streams()
    path = os.path.join(gui.APP_DIR, "web", "server.py")
    if not os.path.isfile(path):
        _write_err("%s: manca il web server: %s\n" % (_PROG, path))
        return 3
    try:
        spec = importlib.util.spec_from_file_location("namzero_web_server", path)
        if spec is None or spec.loader is None:
            raise ImportError("spec non creabile")
        server_module = importlib.util.module_from_spec(spec)
        sys.modules["namzero_web_server"] = server_module
        # Legge NAMZERO_ROOT, NAMZERO_WEB_PORT e NAMZERO_CTL_SOCKET
        # dall'ambiente: le imposta il launcher prima di avviarci.
        spec.loader.exec_module(server_module)
    except Exception as exc:
        _write_err(
            "%s: web/server.py non e' ancora portabile su Windows (%s: %s)\n"
            % (_PROG, type(exc).__name__, exc)
        )
        return 4
    port = int(os.environ.get("NAMZERO_WEB_PORT") or server_module.PORT)
    try:
        srv = server_module.Server(("127.0.0.1", port), server_module.Handler)
    except OSError as exc:
        _write_err("%s: porta %d non disponibile (%s)\n" % (_PROG, port, exc))
        return 1
    print("namzero-web (desktop) su http://127.0.0.1:%d" % port, flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()
    return 0


# ── finestra ───────────────────────────────────────────────────────────────


class WindowsLauncher(gui.Launcher):
    """Stessa macchina di stato del launcher GTK, ciclo grafico pywebview.

    Il modello ereditato: ``prepare()`` avvia i figli, ``_poll_ready()``
    aspetta la porta e decide quando caricare la UI, ``_begin_shutdown()`` /
    ``_poll_shutdown()`` chiudono i figli. Qui cambia solo *dove* si disegna e
    *chi* chiama quei metodi nel tempo.
    """

    def __init__(self, args):
        super().__init__(args)
        self._stop = False
        self._signalled = False

    # ── finestra ──────────────────────────────────────────────────────────

    def _create_window(self):
        import webview

        version = gui.app_version()
        title = ("namzero-lite v" + version) if version else "namzero-lite"
        # Lo splash e' HTML inline: la finestra compare subito e non resta
        # bianca mentre il primo avvio copia config e modelli.
        self.window = webview.create_window(
            title,
            html=gui.splash_html(self.port),
            width=1100,
            height=800,
            min_size=(820, 600),
            text_select=True,
        )
        self.view = None
        # Chiusura della finestra = chiusura dei figli, come il "destroy" di
        # GTK e il windowWillClose di AppKit.
        self.window.events.closed += self._on_window_closed

    def _on_window_closed(self) -> None:
        self._note("finestra chiusa: chiudo motore e web server")
        self._begin_shutdown()

    def _close_window(self) -> None:
        if self.window is not None:
            try:
                self.window.destroy()
                return
            except Exception as exc:  # pragma: no cover - dipende da pywebview
                self._note("chiusura della finestra non riuscita (%s)" % exc)
        self._begin_shutdown()

    def _load_html(self, html: str) -> None:
        """Pagina inline (splash o errore) al posto dell'URL."""
        try:
            self.window.load_html(html)
        except Exception as exc:  # pragma: no cover - dipende da pywebview
            self._note("load_html non riuscita (%s)" % exc)

    def _load_url(self, url: str) -> None:
        try:
            self.window.load_url(url)
        except Exception as exc:  # pragma: no cover - dipende da pywebview
            self._note("load_url non riuscita (%s)" % exc)

    # ── ciclo grafico ─────────────────────────────────────────────────────

    def run(self) -> None:
        try:
            import webview  # noqa: F401  (verifica presto il prerequisito)
        except ImportError as exc:
            _write_err(
                "%s: manca pywebview (%s).\n"
                "Il pacchetto installato dovrebbe contenerlo: reinstalla "
                "namzero-lite.\n" % (_PROG, exc)
            )
            raise SystemExit(3) from exc

        try:
            self._create_window()
        except Exception as exc:
            _write_err(
                "%s: non riesco ad aprire la finestra WebView2 (%s).\n\n"
                "Su Windows 10 serve il runtime 'WebView2 Evergreen', che "
                "Windows 11 ha gia'. Si scarica da\n"
                "https://developer.microsoft.com/microsoft-edge/webview2/\n"
                % (_PROG, exc)
            )
            _message_box(
                "namzero-lite non riesce ad aprire la finestra (WebView2).\n\n"
                "Installa il runtime 'WebView2 Evergreen' dal sito Microsoft "
                "e riprova.", flags=_MB_ICONERROR)
            raise SystemExit(4) from exc

        storage = os.path.join(gui.state_dir(), "webview")
        try:
            os.makedirs(storage, exist_ok=True)
        except OSError:
            storage = None

        self._note("finestra pronta: %s" % self.url)
        try:
            # private_mode=False + storage_path: i cookie del login TONE3000
            # sopravvivono alla chiusura, come il WebContext SQLite di GTK.
            webview.start(
                self._worker,
                debug=bool(self.args.debug),
                private_mode=False,
                storage_path=storage,
            )
        except Exception as exc:
            self._note("avvio della finestra fallito: %s" % exc)
            _message_box(
                "namzero-lite non riesce ad avviare la finestra:\n\n%s"
                % exc, flags=_MB_ICONERROR)
            raise SystemExit(4) from exc
        finally:
            self._finish_children()
        self._note("uscita")

    def _worker(self) -> None:
        """Il "main loop" lato logica: gira nel thread che pywebview avvia.

        pywebview vuole che la finestra nasca e ``start()`` giri sul thread
        principale; tutto il resto (copiare gli asset, avviare i figli,
        aspettare la porta) sta qui, esattamente come lo fa ``run()`` di GTK
        dopo ``Gtk.main()``.
        """
        try:
            if self._stop:
                # La finestra e' stata chiusa mentre pywebview si avviava:
                # non c'e' motivo di far partire dei figli.
                return
            if not self.prepare():
                return          # la pagina d'errore e' gia' stata caricata
            while not self._stop:
                if self._signalled:
                    self._signalled = False
                    self._note("segnale ricevuto: chiudo")
                    self._close_window()
                    return
                if self._poll_ready() == gui.SOURCE_REMOVE:
                    return
                time.sleep(gui.POLL_MS / 1000.0)
        except Exception:
            self._note("errore nel thread di avvio:\n" + traceback.format_exc())
            self._show_error("errore interno del launcher: vedi il log")

    def _schedule(self, ms: int, callback):
        """NSTimer/GLib.timeout_add -> threading.Timer che si riarma.

        Stessa semantica: il callback ritorna True per continuare, False per
        fermarsi (SOURCE_CONTINUE / SOURCE_REMOVE).
        """
        def tick():
            try:
                keep = bool(callback())
            except Exception:  # pragma: no cover - non deve uccidere il timer
                traceback.print_exc()
                keep = False
            if keep and not self._stop:
                self._schedule(ms, callback)

        timer = threading.Timer(ms / 1000.0, tick)
        timer.daemon = True
        timer.start()
        return timer

    def _quit_main_loop(self) -> None:
        # Non c'e' un main loop nostro da fermare: si chiude la finestra e
        # start() ritorna. Se e' gia' chiusa, non c'e' niente da fare.
        window = self.window
        if window is None:
            return
        try:
            window.destroy()
        except Exception:  # pragma: no cover - dipende da pywebview
            pass

    # ── segnali e chiusura ────────────────────────────────────────────────

    def _install_signal_handlers(self) -> None:
        """Ctrl-C da terminale, per l'avvio da riga di comando (sviluppo).

        Un exe senza console non riceve nessuno di questi segnali: la via
        normale di chiusura e' la finestra, e in ogni caso il Job Object
        impedisce ai figli di sopravviverci.
        """
        for sig in (signal.SIGINT, getattr(signal, "SIGTERM", None)):
            if sig is None:
                continue
            try:
                signal.signal(sig, self._on_signal)
            except (ValueError, OSError, AttributeError):
                continue

    def _on_signal(self, _signum, _frame) -> None:
        self._signalled = True

    def _begin_shutdown(self) -> None:
        self._stop = True
        super()._begin_shutdown()

    def _finish_children(self) -> None:
        """Attesa sincrona dopo webview.start(): il processo sta per uscire.

        Il timer di _poll_shutdown puo' non avere avuto il tempo di girare (la
        finestra e' l'ultima cosa che resta), quindi qui si aspetta davvero la
        morte dei figli. Se non muoiono, li uccide il Job Object alla chiusura
        del processo: questo e' solo il caso educato.
        """
        self._begin_shutdown()
        deadline = time.monotonic() + gui.TERM_TIMEOUT_S + gui.KILL_TIMEOUT_S + 1.0
        while time.monotonic() < deadline:
            if all(p.poll() is not None for p in self._children):
                break
            time.sleep(0.05)
        for proc in self._children:
            if proc.poll() is None:
                try:
                    proc.kill()
                except OSError:
                    pass
        self._release_job()

    # ── avvisi: niente dialoghi GTK ───────────────────────────────────────

    def _warn_engine_running(self) -> None:
        text = (
            "namzero-lite e' gia' in esecuzione.\n\n"
            "Un altro motore tiene il lock, quindi non ne avvio un secondo.\n"
            "La finestra si collega alla web UI gia' attiva.\n\n"
            "Per fermare il motore chiudi l'altra finestra di namzero-lite."
        )
        self._note("motore gia' attivo (lock %s): non ne avvio un secondo"
                   % gui.ENGINE_LOCK)
        # In un thread: MessageBoxW blocca, e il thread di avvio deve poter
        # continuare ad aspettare la porta della UI gia' attiva.
        threading.Thread(
            target=_message_box, args=(text, _PROG, _MB_ICONWARNING),
            daemon=True).start()

    def _web_command(self) -> list[str]:
        if getattr(sys, "frozen", False):
            return [sys.executable, "--web-server"]
        return [sys.executable, os.path.abspath(__file__), "--web-server"]


# ── avvio ──────────────────────────────────────────────────────────────────


def main(argv=None) -> int:
    argv = list(sys.argv[1:] if argv is None else argv)

    # Ruolo "web server": lo lancia il launcher stesso come figlio.
    if "--web-server" in argv:
        return _run_web_server()

    args = gui.parse_args(argv)

    refusal = gui.root_refusal()
    if refusal:  # su Windows non scatta mai; resta per simmetria col gemello
        _write_err("%s: %s\n" % (_PROG, refusal))
        return 2

    try:
        launcher = WindowsLauncher(args)
    except ValueError as exc:
        _write_err("%s: %s\n" % (_PROG, exc))
        return 2
    try:
        launcher.run()
    except KeyboardInterrupt:
        launcher.force_kill()
        return 130
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
