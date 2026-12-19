#!/usr/bin/env python3
"""Front-end macOS di namzero-lite: finestra nativa WKWebView.

Perche' e' cosi' corto: tutto cio' che non e' disegno - config per-utente,
copia degli asset, avvio del motore e del web server, attesa della porta,
chiusura ordinata dei figli - sta gia' in ``namzero-lite-gui.py`` e viene
riusato importandolo. Qui si sostituisce solo il ciclo grafico: NSApplication
al posto di Gtk.main(), WKWebView al posto di WebKitGTK.

La conseguenza pratica: una correzione alla logica di avvio vale per Linux e
per macOS insieme, e non ci sono due copie da tenere allineate.
"""

from __future__ import annotations

import importlib.util
import os
import signal
import sys
import traceback

# ── import della logica condivisa ─────────────────────────────────────────
# Il launcher condiviso ricava le posizioni da NAMZERO_APP_DIR, quindi va
# impostata PRIMA di importarlo. Dentro il bundle la directory e' Contents/
# Resources/app.
_HERE = os.path.dirname(os.path.abspath(__file__))
os.environ.setdefault("NAMZERO_APP_DIR", _HERE)

_shared_path = os.path.join(_HERE, "namzero-lite-gui.py")
_spec = importlib.util.spec_from_file_location("namzero_gui", _shared_path)
if _spec is None or _spec.loader is None:  # pragma: no cover - bundle rotto
    sys.stderr.write("namzero-lite: manca %s nel bundle\n" % _shared_path)
    raise SystemExit(1)
gui = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(gui)

import objc  # noqa: E402  (dopo la preparazione dell'ambiente)
from AppKit import (  # noqa: E402
    NSApp,
    NSAppearance,
    NSAppearanceNameDarkAqua,
    NSApplication,
    NSApplicationActivationPolicyRegular,
    NSBackingStoreBuffered,
    NSImage,
    NSMakeRect,
    NSMenu,
    NSMenuItem,
    NSTerminateCancel,
    NSTimer,
    NSWindow,
    NSWindowStyleMaskClosable,
    NSWindowStyleMaskMiniaturizable,
    NSWindowStyleMaskResizable,
    NSWindowStyleMaskTitled,
)
from Foundation import NSObject, NSURL, NSURLRequest  # noqa: E402
from WebKit import WKWebView, WKWebViewConfiguration  # noqa: E402

# ── namzero:// (I4 di PIANO_PLUGIN.md) ─────────────────────────────────────
# Il bottone del plugin apre "namzero://instance/<iid>": LaunchServices avvia
# (o riporta in primo piano) l'app e consegna l'URL ad application:openURLs:.
# L'app potrebbe non essere ancora pronta a parlarne: il venv si crea al
# primo avvio (possibile rete) e il web server sale dopo. L'URL si accoda e
# lo si risolve con tentativi: la finestra naviga a ?instance=<iid> appena
# l'app e' up. La porta della web app non e' una costante (se la preferita e'
# presa, il launcher ne scansce una): la vera la sa il launcher quando e' su.
_PENDING_URLS = []


def _open_instance_url(url: str, port: int | None = None) -> str:
    """namzero://instance/<iid> -> URL HTTP del bersaglio; vuoto se non e' il
    nostro formato. Iid e' la stessa identita' del canale GUI (pid-N). La
    porta e' quella reale della web app (launcher.port): None = fallback
    NAMZERO_WEB_PORT/8080, per i test senza launcher."""
    prefix = "namzero://instance/"
    if not url.startswith(prefix):
        return ""
    iid = url[len(prefix):].strip()
    if not iid:
        return ""
    if port is None:
        port = int(os.environ.get("NAMZERO_WEB_PORT") or "8080")
    return "http://127.0.0.1:%d/?instance=%s" % (port, iid)

# Delegate della WKWebView (dialoghi, pannello file, download): modulo a parte
# perche' si prova da solo. Senza, alert/confirm/prompt tornano "annulla" e i
# pulsanti che li usano sembrano rotti - in silenzio, che e' il peggio.
_wk_spec = importlib.util.spec_from_file_location(
    "namzero_wkdelegate", os.path.join(_HERE, "namzero-lite-wkdelegate.py"))
if _wk_spec is None or _wk_spec.loader is None:  # pragma: no cover - bundle rotto
    sys.stderr.write("namzero-lite: manca namzero-lite-wkdelegate.py nel bundle\n")
    raise SystemExit(1)
wkdelegate = importlib.util.module_from_spec(_wk_spec)
_wk_spec.loader.exec_module(wkdelegate)


class AppDelegate(NSObject):
    """Chiusura finestra e Cmd+Q devono passare dalla pulizia dei figli."""

    launcher = None

    def application_openURLs_(self, _app, urls) -> bool:
        # L'app arrivata qui via namzero:// (avviata o riportata davanti da
        # LaunchServices). Solo accodare qui: il servizio vero gira sul main
        # thread DOPO il ritorno (performSelector...), mai synchrono dentro
        # l'AppleEvent — li' dentro AppKit lo ri-consegna in re-entrancy e si
        # ottiene una raffica di decine di eventi identici.
        handled = False
        for u in urls or []:
            abs_url = u.absoluteString() if hasattr(u, "absoluteString") else str(u)
            if abs_url.startswith("namzero://"):
                _PENDING_URLS.append(abs_url)
                handled = True
        if handled:
            self.performSelectorOnMainThread_withObject_waitUntilDone_(
                "serviceURLs:", None, False)
        return handled

    def serviceURLs_(self, _arg) -> None:
        if self.launcher is not None:
            self.launcher._service_pending_urls()

    def urlProbe_(self, _timer) -> None:
        # Il timer ha bisogno di un target NSObject (AppDelegate), non del
        # MacLauncher (classe Python pura): delega il tick al launcher.
        if self.launcher is not None:
            self.launcher._url_probe_tick()

    def windowWillClose_(self, _notification):
        self.launcher._begin_shutdown()

    def applicationShouldTerminateAfterLastWindowClosed_(self, _app):
        return True

    def applicationShouldTerminate_(self, _app):
        # Non si lascia terminare Cocoa: prima vanno chiusi motore e web
        # server, altrimenti restano orfani con il lock /tmp preso e il
        # prossimo avvio non parte.
        self.launcher._begin_shutdown()
        return NSTerminateCancel


class MacLauncher(gui.Launcher):
    """Stessa macchina di stato, ciclo grafico diverso."""

    def __init__(self, args):
        super().__init__(args)
        self._delegate = None
        self._signal_read = -1
        self._signal_write = -1
        self._signal_seen = False
        self._url_probe_timer = None
        self._pending_target = None
        self._shown_url = None

    # ── finestra ──────────────────────────────────────────────────────────

    def _build_window(self) -> None:
        rect = NSMakeRect(0, 0, 1100, 800)
        style = (NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                 | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
        window = NSWindow.alloc().initWithContentRect_styleMask_backing_defer_(
            rect, style, NSBackingStoreBuffered, False)
        version = gui.app_version()
        window.setTitle_("namzero-lite v" + version if version else "namzero-lite")
        window.setMinSize_((820, 600))
        # La UI e' scura: la finestra deve esserlo anche nelle parti native
        # (barra del titolo, menu contestuali), altrimenti il contrasto cambia
        # da una zona all'altra.
        window.setAppearance_(NSAppearance.appearanceNamed_(NSAppearanceNameDarkAqua))

        config = WKWebViewConfiguration.alloc().init()
        view = WKWebView.alloc().initWithFrame_configuration_(rect, config)
        view.setAutoresizingMask_(2 | 16)   # larghezza+altezza elastiche
        window.setContentView_(view)

        self.window = window
        self.view = view
        if self._delegate is None:
            self._delegate = AppDelegate.alloc().init()
            self._delegate.launcher = self
        window.setDelegate_(self._delegate)
        # I delegate della vista vanno TENUTI VIVI: WKWebView.UIDelegate e'
        # una proprieta' weak, e senza un riferimento il delegato muore alla
        # prima garbage collection. Il sintomo sarebbe di nuovo "confirm non
        # fa niente", senza nessun errore da nessuna parte.
        self._webview_delegates = wkdelegate.install(
            view,
            download_dir=os.path.expanduser("~/Downloads"),
            on_download_done=self._on_download_done,
            on_download_failed=self._on_download_failed)
        window.center()
        window.makeKeyAndOrderFront_(None)
        if os.environ.get("NAMZERO_DEBUG_WINDOW"):
            self._note("finestra: visibile=%s id=%s frame=%s alpha=%s" % (
                bool(window.isVisible()), window.windowNumber(), window.frame(),
                window.alphaValue()))
        view.loadRequest_(NSURLRequest.requestWithURL_(
            NSURL.URLWithString_(self.url)))

    def _load_html(self, html: str) -> None:
        self.view.loadHTMLString_baseURL_(html, NSURL.URLWithString_("about:blank"))

    def _on_download_failed(self, name: str, errore: str) -> None:
        """Un export non e' riuscito: senza questa riga il file mancante non
        avrebbe spiegazione da nessuna parte (la UI non ha un posto dove
        mostrarlo che sopravviva al prossimo snapshot)."""
        self._note("download fallito: %s (%s)" % (name, errore))

    def _on_download_done(self, name: str) -> None:
        """Un file esportato e' stato salvato: lascia traccia nel log.

        La UI non ha un posto dove dire "salvato" che sopravviva al prossimo
        snapshot SSE (statustext viene riscritta), quindi il messaggio va nel
        log: chi cerca il file esportato lo trova la'.
        """
        self._note("download completato: %s" % name)

    def _load_url(self, url: str) -> None:
        self.view.loadRequest_(
            NSURLRequest.requestWithURL_(NSURL.URLWithString_(url)))

    def _service_pending_urls(self) -> None:
        """Risolve le URL namzero:// accodate: naviga all'ultima utile appena
        la web app risponde (navigare prima mostrerebbe l'errore del server
        giu', e resterebbe sullo schermo fino al prossimo caricamento). Con
        piu' eventi ravvicinati vince l'ultimo (l'ultima traccia cliccata)."""
        if not _PENDING_URLS or self.view is None:
            return
        # Collassa la coda: si naviga all'ultima richiesta.
        self._pending_target = _PENDING_URLS[-1]
        _PENDING_URLS.clear()
        if not _open_instance_url(self._pending_target):
            self._pending_target = None
            return
        if self._url_probe_timer is None:
            # Il target del timer deve essere un NSObject: l'AppDelegate
            # (gia' vivo nel ciclo Cocoa), non MacLauncher che e' una classe
            # Python pura.
            target = getattr(self, "_delegate", None)
            if target is None:
                return
            self._url_probe_timer = NSTimer.scheduledTimerWithTimeInterval_target_selector_userInfo_repeats_(
                0.5, target, "@selector(urlProbe:)", None, True)  # ripete
        # Prova subito: se il server e' gia' su non si aspetta il primo tick.
        self._url_probe_tick()

    def _url_probe_tick(self) -> None:
        import urllib.request
        if not self._pending_target:
            if self._url_probe_timer is not None:
                self._url_probe_timer.invalidate()
                self._url_probe_timer = None
            return
        port = int(getattr(self, "port", 0) or 0)
        if port <= 0:
            return  # il server non e' ancora su: si riprova al prossimo tick
        try:
            urllib.request.urlopen("http://127.0.0.1:%d/" % port,
                                   timeout=1.0).read(16)
            ready = True
        except Exception:
            ready = False
        if not ready:
            return  # si riprova al prossimo tick (il venv/server possono
                    # volerci: primo avvio, creazione ambiente)
        url = _open_instance_url(self._pending_target, port)
        self._pending_target = None
        if self._url_probe_timer is not None:
            self._url_probe_timer.invalidate()
            self._url_probe_timer = None
        if not url or url == getattr(self, "_shown_url", None):
            return
        self._shown_url = url
        self._note("istanza: %s" % url)
        self._load_url(url)
        NSApp.activateIgnoringOtherApps_(True)

    # ── ciclo grafico ─────────────────────────────────────────────────────

    def _main_loop(self) -> None:
        NSApp.run()

    def _schedule(self, ms: int, callback):
        """NSTimer al posto di GLib.timeout_add, stessa semantica.

        Il callback ritorna True per continuare: se ritorna False il timer si
        invalida da solo, come SOURCE_REMOVE su GLib.
        """
        state = {}

        def tick(_timer):
            try:
                keep = bool(callback())
            except Exception:  # pragma: no cover - non deve uccidere il loop
                traceback.print_exc()
                keep = False
            if not keep:
                timer = state.get("timer")
                if timer is not None:
                    timer.invalidate()

        timer = NSTimer.scheduledTimerWithTimeInterval_repeats_block_(
            ms / 1000.0, True, tick)
        state["timer"] = timer
        return timer

    def _quit_main_loop(self) -> None:
        # stop_ esce dal run loop e lascia finire lo script: i figli sono gia'
        # stati chiusi da _begin_shutdown/_poll_shutdown.
        NSApp.stop_(None)

    def _close_window(self) -> None:
        if self.window is not None:
            self.window.close()   # windowWillClose -> _begin_shutdown
        else:
            self._begin_shutdown()

    # ── segnali ───────────────────────────────────────────────────────────

    def _install_signal_handlers(self) -> None:
        # Dentro NSApp.run() il codice e' C: un handler Python non verrebbe
        # eseguito finche' l'interprete non riprende il controllo. Si usa la
        # sveglia su pipe: il segnale scrive un byte, un timer lo legge.
        read_fd, write_fd = os.pipe()
        # Entrambe le estremita' non bloccanti: set_wakeup_fd lo pretende dal
        # 3.13 (prima bastava, ma il write bloccante in un handler di segnale
        # e' comunque una cattiva idea).
        os.set_blocking(read_fd, False)
        os.set_blocking(write_fd, False)
        self._signal_read = read_fd
        self._signal_write = write_fd
        # warn_on_full_buffer=False: se il pipe si riempie (molti segnali di
        # fila) non deve scrivere in stderr dal contesto del segnale.
        try:
            signal.set_wakeup_fd(write_fd, warn_on_full_buffer=False)
        except TypeError:  # pragma: no cover - Python < 3.7
            signal.set_wakeup_fd(write_fd)
        for sig in (signal.SIGINT, signal.SIGTERM):
            signal.signal(sig, self._on_signal)
        self._schedule(200, self._poll_signals)

    def _on_signal(self, signum, _frame) -> None:
        # Deve restare banale: gira in un contesto in cui non si puo' fare
        # quasi nulla. Solo un flag.
        self._signal_seen = True

    def _poll_signals(self):
        try:
            if self._signal_read >= 0:
                while True:
                    try:
                        if not os.read(self._signal_read, 64):
                            break
                    except BlockingIOError:
                        break
                    except OSError:
                        break
        except OSError:
            pass
        if self._signal_seen:
            self._signal_seen = False
            self._note("segnale ricevuto: chiudo")
            self._close_window()
            return gui.SOURCE_REMOVE
        return gui.SOURCE_CONTINUE

    # ── avvisi: niente dialoghi GTK ───────────────────────────────────────

    def _warn_engine_running(self) -> None:
        # Su macOS non c'e' systemd da citare: si dice solo che il motore c'e'
        # gia' e che la finestra si collega a quello.
        self._note(
            "motore gia' attivo (lock %s): la finestra si collega a quello"
            % gui.ENGINE_LOCK
        )

    def _show_error(self, detail: str) -> None:
        self._load_html(gui.error_html(self.port, self.log_path, detail,
                                       self._log_tail(), True))

    # ── avvio ─────────────────────────────────────────────────────────────

    def _apply_bundle_icon(self, app) -> None:
        """Icona del processo, presa dalla .icns del bundle.

        Il Finder mostra gia' l'icona giusta perche' legge il bundle. Il
        processo pero' non e' l'eseguibile del bundle: Contents/MacOS/
        namzero-lite e' uno script che fa exec del python del venv, che sta in
        ~/Library/Application Support. Dopo l'exec LaunchServices non ha piu'
        l'app bundle sotto il binario in esecuzione e per Dock, Cmd-Tab e
        finestre usa l'icona che trova associata al processo (capita quella
        vecchia, rimasta in cache da un'installazione precedente). Impostarla
        qui la rende indipendente da come il processo e' stato avviato.
        """
        resources = os.path.dirname(_HERE)          # Contents/Resources
        icns = os.path.join(resources, "namzero-lite.icns")
        img = None
        if os.path.exists(icns):
            img = NSImage.alloc().initWithContentsOfFile_(icns)
        if img is None:
            # Ultima risorsa: il nome registrato nel bundle (NSImage cerca
            # anche nelle Resources dell'app).
            img = NSImage.imageNamed_("namzero-lite")
        if img is None:
            self._note("icona: nessuna .icns nel bundle")
            return
        app.setApplicationIconImage_(img)

    def run(self) -> None:
        app = NSApplication.sharedApplication()
        app.setActivationPolicy_(NSApplicationActivationPolicyRegular)
        # Prima di far comparire qualunque finestra: da qui in poi Dock e
        # Cmd-Tab leggono questa immagine.
        self._apply_bundle_icon(app)
        # Il delegate dell'applicazione va impostato PRIMA di finishLaunching:
        # LaunchServices consegna l'URL di avvio (kAEGetURL/openURLs) durante
        # il finishing, e senza il delegate quell'evento va perso (la prima
        # apertura da URL non navigava all'istanza). Va anche tenuto vivo in
        # self._delegate.
        if self._delegate is None:
            self._delegate = AppDelegate.alloc().init()
            self._delegate.launcher = self
        app.setDelegate_(self._delegate)
        # Senza NSApplicationMain (qui non c'e': siamo uno script Python)
        # finishLaunching va chiamato a mano, altrimenti le finestre create
        # prima di run() possono non comparire sullo schermo.
        app.finishLaunching()
        self._build_window()          # come fa run() di GTK, prima di prepare()
        self._build_application_menu()
        app.activateIgnoringOtherApps_(True)
        # URL namzero:// consegna alla partenza (lancio dal bottone del
        # plugin, app chiusa): LaunchServices li passa come documenti. Si
        # accodano e il probe li naviga quando la web app e' su.
        args = getattr(self, "_open_args", None)
        if not args:
            import sys as _sys
            args = _sys.argv[1:]
        for a in args:
            if a.startswith("namzero://"):
                _PENDING_URLS.append(a)
        if _PENDING_URLS:
            self._service_pending_urls()

        if not self.prepare():
            self._main_loop()
            return
        self._schedule(gui.POLL_MS, self._poll_ready)
        self._main_loop()
        self._note("uscita")

    def _build_application_menu(self) -> None:
        menubar = NSMenu.alloc().init()
        app_item = NSMenuItem.alloc().init()
        menubar.addItem_(app_item)
        app_menu = NSMenu.alloc().init()
        app_menu.addItemWithTitle_action_keyEquivalent_(
            "Avvia il motore standalone", "startEngine:", "")
        app_menu.addItemWithTitle_action_keyEquivalent_(
            "Chiudi namzero-lite", "terminate:", "q")
        app_item.setSubmenu_(app_menu)
        NSApp.setMainMenu_(menubar)

    def startEngine_(self, _sender) -> None:
        # Il motore e' on-demand dall'era plugin (I5): l'app aperta via URL
        # non lo avvia, per non rubare CPU al DAW.
        self.launcher.request_engine()


def main(argv=None) -> int:
    argv = list(sys.argv[1:] if argv is None else argv)

    # Il web server e il motore devono girare con un interprete che esiste
    # davvero: /usr/bin/python3 su macOS e' quello dei Command Line Tools e
    # senza di essi e' uno stub che si lamenta. Qui si usa lo stesso
    # interprete che sta eseguendo questo file (il venv del bundle).
    gui.SYSTEM_PYTHON = sys.executable

    args = gui.parse_args(argv)

    refusal = gui.root_refusal()
    if refusal:
        sys.stderr.write("namzero-lite: %s\n" % refusal)
        return 2

    try:
        launcher = MacLauncher(args)
    except ValueError as exc:
        sys.stderr.write("namzero-lite: %s\n" % exc)
        return 2
    try:
        launcher.run()
    except KeyboardInterrupt:
        launcher.force_kill()
        return 130
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
