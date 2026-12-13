#!/usr/bin/env python3
"""Prova della UI dentro una WKWebView vera (macOS + PyObjC).

Perche' esiste: questo guasto non si vede in un browser. In WKWebView senza
``WKUIDelegate`` i dialoghi di JavaScript non compaiono e WebKit risponde
"annulla" da sola: ``confirm()`` -> ``false``, ``prompt()`` -> ``null``. I
pulsanti *Nuovo*, *Elimina*, *Importa* ed *Esporta* si premono e non succede
niente, senza un errore da nessuna parte. In Chrome funzionano: per questo un
test "della pagina" non lo trova.

Cosa verifica, sulla pagina vera servita dal server vero:
  1. il prompt di *Nuovo* arriva al delegato e il preset viene creato;
  2. *Esporta* salva un file nella cartella indicata (delegato di download);
  3. il confirm di *Elimina* arriva al delegato e lo slot viene tolto.

I due dialoghi sono sostituiti da risposte automatiche: una NSAlert modale
bloccherebbe lo script. Il resto e' reale (WebKit, pagina, HTTP, motore).

Non entra in ctest: richiede macOS, PyObjC e una sessione grafica. Si lancia a
mano dalla radice del repo:

    <venv-con-pyobjc>/bin/python3 test/webview_macos_test.py

Salta (exit 0) se manca qualcosa, cosi' non rompe un giro su altre macchine.
"""
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

QUI = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(QUI)
ENGINE = os.path.join(REPO, "build-mac", "namzero-lite")
SERVER = os.path.join(REPO, "web", "server.py")
WKDELEGATE = os.path.join(REPO, "packaging", "macos", "namzero-lite-wkdelegate.py")


def salta(motivo):
    print("saltato: %s" % motivo)
    raise SystemExit(0)


if sys.platform != "darwin":
    salta("serve macOS")
try:
    import objc  # noqa: F401
    from AppKit import NSApplication, NSBackingStoreBuffered, NSDefaultRunLoopMode
    from AppKit import NSDate, NSRect, NSWindow, NSWindowStyleMaskTitled
    from Foundation import NSURL, NSURLRequest
    from WebKit import WKWebView, WKWebViewConfiguration
except Exception as exc:  # pragma: no cover - dipende dalla macchina
    salta("manca PyObjC/WebKit (%s)" % exc)
if not os.path.isfile(ENGINE):
    salta("manca %s: compila prima (./scripts/build-mac.sh)" % ENGINE)
if not os.path.isfile(WKDELEGATE):
    salta("manca %s" % WKDELEGATE)

import importlib.util

_spec = importlib.util.spec_from_file_location("wk", WKDELEGATE)
wk = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(wk)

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


def porta_libera():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


class Auto(wk.WebKitDelegates):
    """Risponde ai dialoghi senza aprire finestre (bloccherebbero lo script)."""

    prompt_value = "da-webview"
    confirm_value = True
    chieste = None

    @objc.typedSelector(b"v@:@@@@?<v@?c>")
    def webView_runJavaScriptConfirmPanelWithMessage_initiatedByFrame_completionHandler_(
            self, _w, message, _f, handler):
        self.chieste.append("confirm")
        handler(bool(self.confirm_value))

    @objc.typedSelector(b"v@:@@@@@?<v@?@>")
    def webView_runJavaScriptTextInputPanelWithPrompt_defaultText_initiatedByFrame_completionHandler_(
            self, _w, prompt, _default, _f, handler):
        self.chieste.append("prompt")
        handler(self.prompt_value)


def main():
    radice = tempfile.mkdtemp(prefix="namzero-webview-")
    downloads = os.path.join(radice, "downloads")
    os.makedirs(downloads)
    shutil.copytree(os.path.join(REPO, "config"), os.path.join(radice, "config"))
    sock = os.path.join(radice, "ctl.sock")
    porta_http = porta_libera()

    env = dict(os.environ)
    env["NAMZERO_CTL_SOCKET"] = sock
    env["NAMZERO_ROOT"] = radice
    env["NAMZERO_WEB_PORT"] = str(porta_http)
    env["NAMZERO_WEB_BIND"] = "127.0.0.1"
    # Lock separato: senza, se l'app e' aperta (tiene /tmp/namzero-lite.lock)
    # il motore di prova non parte, tutte le pagine restano senza stato e il
    # test fallisce per un motivo che non c'entra con la UI.
    env["NAMZERO_LOCK"] = os.path.join(radice, "engine.lock")
    env["PYTHONDONTWRITEBYTECODE"] = "1"

    # cwd = radice di prova: il motore apre config/presets.json RELATIVO alla
    # cwd, e deve vedere la stessa lista del web server (NAMZERO_ROOT). Con
    # cwd = REPO il motore lavorava sulla config del repo mentre il server
    # modificava la copia temporanea: due mondi, e i test passavano per caso.
    motore = subprocess.Popen(
        [ENGINE, "-p", os.path.join(radice, "config", "presets", "plexi.json")],
        env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, cwd=radice)
    web = None
    try:
        for _ in range(80):
            if os.path.exists(sock):
                break
            time.sleep(0.1)
        web = subprocess.Popen([sys.executable, SERVER], env=env,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                               cwd=REPO)
        url = "http://127.0.0.1:%d/" % porta_http
        for _ in range(80):
            try:
                with socket.create_connection(("127.0.0.1", porta_http), timeout=0.2):
                    break
            except OSError:
                time.sleep(0.1)

        app = NSApplication.sharedApplication()
        app.finishLaunching()
        rect = NSRect((0, 0), (1200, 800))
        finestra = NSWindow.alloc().initWithContentRect_styleMask_backing_defer_(
            rect, NSWindowStyleMaskTitled, NSBackingStoreBuffered, False)
        vista = WKWebView.alloc().initWithFrame_configuration_(
            rect, WKWebViewConfiguration.alloc().init())
        finestra.setContentView_(vista)
        finestra.makeKeyAndOrderFront_(None)

        delegati = Auto.alloc().init()
        delegati.chieste = []
        delegati.download_dir = downloads
        # Nei test il pannello di salvataggio non si puo' cliccare: la
        # destinazione la decide questa funzione. Il pannello vero e' coperto
        # da un controllo a parte (test diretto del delegato).
        scelte = {"n": 0}

        def scegli(nome):
            scelte["n"] += 1
            return os.path.join(downloads, "%02d-%s" % (scelte["n"], nome))

        delegati.choose_destination = scegli

        # Import: il pannello file non si puo' cliccare da un test, quindi la
        # scelta la fa questa funzione. Registra anche l'ordine delle chiamate:
        # la conferma deve arrivare DOPO la scelta, perche' un dialogo modale
        # prima del click sull'input consuma il gesto utente e il pannello non
        # si apre affatto (era il difetto: Importa sembrava morto).
        importati = {"percorso": None, "prima_della_conferma": None}

        def scegli_file(_parameters):
            importati["prima_della_conferma"] = "confirm" not in delegati.chieste
            return [importati["percorso"]] if importati["percorso"] else None

        delegati.choose_file = scegli_file
        # Tenuto vivo: WKWebView.UIDelegate e' weak.
        vista.setUIDelegate_(delegati)
        vista.setNavigationDelegate_(delegati)

        def pompa(secondi):
            fine = time.time() + secondi
            while time.time() < fine:
                ev = app.nextEventMatchingMask_untilDate_inMode_dequeue_(
                    0xFFFFFFFF, NSDate.dateWithTimeIntervalSinceNow_(0.05),
                    NSDefaultRunLoopMode, True)
                if ev is not None:
                    app.sendEvent_(ev)

        def attendi(condizione, timeout=15.0, passo=0.25):
            """Poll finche' `condizione()` e' vera: il motore fa due re-exec."""
            fine = time.time() + timeout
            while time.time() < fine:
                if condizione():
                    return True
                pompa(passo)
            return False

        def conta_opzioni():
            v = js("document.querySelectorAll('#presetselect option').length")
            try:
                return int(v)
            except (TypeError, ValueError):
                return -1

        def js(codice, attesa=4.0):
            esito = {}
            vista.evaluateJavaScript_completionHandler_(
                codice, lambda r, e: esito.update(r=r, e=e))
            t0 = time.time()
            while time.time() - t0 < attesa and "r" not in esito:
                pompa(0.1)
            return esito.get("r", "ERR:%s" % esito.get("e"))

        vista.loadRequest_(NSURLRequest.requestWithURL_(NSURL.URLWithString_(url)))
        pompa(3.5)

        opzioni = js("document.querySelectorAll('#presetselect option').length")
        check("la pagina si carica e il server risponde", opzioni and int(opzioni) > 0,
              opzioni)

        print("\nNuovo")
        # Cosa e' selezionato prima: il nuovo deve finire subito dopo QUESTO.
        prima = js("(()=>{const o=[...document.querySelectorAll('#presetselect option')];"
                   "const sel=Number(document.getElementById('presetselect').value);"
                   "return {slot:sel, nome:o[sel]?o[sel].textContent:'-'};})()")
        quante_prima = conta_opzioni()
        js("document.getElementById('presetNew').click(); 'ok'")
        check("il prompt arriva al delegato", "prompt" in delegati.chieste,
              delegati.chieste)
        # Il motore fa due re-exec (reload + spostamento sul nuovo preset), e la
        # lista si aggiorna quando il processo nuovo risponde.
        check("la lista cresce di uno", attendi(lambda: conta_opzioni() == quante_prima + 1),
              "%s -> %s" % (quante_prima, conta_opzioni()))
        # Il motore deve essere finito sul nuovo slot (SSE → combo).
        attendi(lambda: js("Number(document.getElementById('presetselect').value)")
                == prima["slot"] + 1)
        dopo = js("(()=>{const o=[...document.querySelectorAll('#presetselect option')];"
                  "const sel=Number(document.getElementById('presetselect').value);"
                  "return {selezionato:sel, nome:o[sel]?o[sel].textContent:'-',"
                  " precedente:o[sel-1]?o[sel-1].textContent:'-'};})()")
        check("il nuovo preset sta subito dopo quello duplicato",
              dopo and dopo.get("selezionato") == prima["slot"] + 1
              and dopo.get("nome") == delegati.prompt_value, dopo)
        check("l'originale duplicato resta subito prima della copia",
              dopo and dopo.get("precedente") == prima.get("nome"),
              {"prima": prima, "dopo": dopo})

        print("\nEsporta")
        # Tre click di fila: con la cache HTTP attiva il secondo poteva essere
        # servito dalla cache e non diventare un download ("a volte non
        # scarica"). Il server manda no-store e la UI aggiunge un parametro
        # anti-cache; qui si verifica che tre click producano tre file.
        for _ in range(3):
            js("document.getElementById('presetDownload').click(); 'ok'")
            pompa(1.2)
        rotella = js("document.getElementById('spinner').className")
        check("la rotella non appare sul download", rotella == "hidden", rotella)
        file_scaricati = sorted(os.listdir(downloads))
        check("tre export producono tre file", len(file_scaricati) == 3,
              file_scaricati)
        if file_scaricati:
            percorso = os.path.join(downloads, file_scaricati[0])
            try:
                with open(percorso, encoding="utf-8") as f:
                    doc = json.load(f)
                check("il file e' un preset JSON valido", "slots" in doc, list(doc)[:5])
            except Exception as exc:
                check("il file e' un preset JSON valido", False, exc)

        print("\nExport annullato")
        delegati.choose_destination = lambda nome: None   # utente che annulla
        prima = len(os.listdir(downloads))
        js("document.getElementById('presetDownload').click(); 'ok'")
        pompa(2.0)
        check("annullare non scrive file", len(os.listdir(downloads)) == prima,
              os.listdir(downloads))
        delegati.choose_destination = scegli

        print("\nImporta")
        # Un preset riconoscibile, in una cartella temporanea: dopo l'import il
        # file del preset selezionato deve contenerlo.
        mio = os.path.join(radice, "mio-preset.json")
        with open(mio, "w", encoding="utf-8") as f:
            json.dump({"version": 1, "name": "da-import", "slots": [],
                       "audio": {"device": "importato-dal-test"}}, f)
        importati["percorso"] = mio
        delegati.chieste.clear()
        js("document.getElementById('presetUploadBtn').click(); 'ok'")
        pompa(3.0)
        check("il pannello di scelta file viene aperto",
              importati["prima_della_conferma"] is not None, importati)
        check("e si apre PRIMA della conferma (il gesto non e' consumato)",
              importati["prima_della_conferma"] is True, importati)
        selezionato = js("document.getElementById('presetselect')"
                         ".selectedOptions[0].textContent")
        percorso_preset = os.path.join(radice, "config", "presets",
                                       str(selezionato) + ".json")
        try:
            with open(percorso_preset, encoding="utf-8") as f:
                contenuto = json.load(f)
        except OSError as exc:
            contenuto = {"errore": str(exc)}
        check("il file scelto sostituisce il preset selezionato",
              (contenuto.get("audio") or {}).get("device") == "importato-dal-test",
              contenuto.get("audio"))

        print("\nElimina")
        quante = conta_opzioni()
        js("document.getElementById('presetDelete').click(); 'ok'")
        check("il confirm arriva al delegato",
              attendi(lambda: "confirm" in delegati.chieste),
              delegati.chieste)
        check("lo slot viene tolto", attendi(lambda: conta_opzioni() == quante - 1),
              "%s -> %s" % (quante, conta_opzioni()))
    finally:
        for p in (web, motore):
            if p is not None:
                p.terminate()
        time.sleep(0.5)
        for p in (web, motore):
            if p is not None and p.poll() is None:
                p.kill()

    if falliti:
        print("\n%d controlli falliti: %s" % (len(falliti), ", ".join(falliti)))
        return 1
    print("\n%d controlli, tutti passano" % verifiche)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
