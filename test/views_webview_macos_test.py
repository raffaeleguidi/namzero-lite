#!/usr/bin/env python3
"""Prove delle due viste sintetiche dentro una WKWebView vera (macOS).

Perche' un test a parte e non un controllo "di pagina": qui si verifica quello
che un test di stringhe non puo' vedere - che il tap su un blocco cambi lo
stato nel motore, che il filter NON sia cliccabile (si accende solo con
l'auto-engage) e che scegliendo un preset si finisca sulla stomp mostrando il
preset giusto.

Serve macOS + PyObjC, quindi non entra in ctest. Si lancia a mano:

    <venv-con-pyobjc>/bin/python3 test/views_webview_macos_test.py

Salta (exit 0) se manca qualcosa, cosi' non rompe un giro altrove.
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


def salta(motivo):
    print("saltato: %s" % motivo)
    raise SystemExit(0)


if sys.platform != "darwin":
    salta("serve macOS")
try:
    from AppKit import (NSApplication, NSBackingStoreBuffered, NSDate,
                        NSDefaultRunLoopMode, NSRect, NSWindow,
                        NSWindowStyleMaskTitled)
    from Foundation import NSURL, NSURLRequest
    from WebKit import WKWebView, WKWebViewConfiguration
except Exception as exc:  # pragma: no cover
    salta("manca PyObjC/WebKit (%s)" % exc)
if not os.path.isfile(ENGINE):
    salta("manca %s: compila prima (./scripts/build-mac.sh)" % ENGINE)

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


def main():
    radice = tempfile.mkdtemp(prefix="namzero-viste-")
    shutil.copytree(os.path.join(REPO, "config"), os.path.join(radice, "config"))
    sock = os.path.join(radice, "ctl.sock")
    porta = porta_libera()

    env = dict(os.environ)
    env["NAMZERO_CTL_SOCKET"] = sock
    env["NAMZERO_ROOT"] = radice
    env["NAMZERO_WEB_PORT"] = str(porta)
    env["NAMZERO_WEB_BIND"] = "127.0.0.1"
    # Lock separato: senza, se l'app e' aperta (tiene /tmp/namzero-lite.lock)
    # il motore di prova non parte, tutte le pagine restano senza stato e il
    # test fallisce per un motivo che non c'entra con la UI.
    env["NAMZERO_LOCK"] = os.path.join(radice, "engine.lock")
    env["PYTHONDONTWRITEBYTECODE"] = "1"

    # cwd = radice di prova: il motore apre config/presets.json relativo alla
    # cwd (con cwd = REPO misurerebbe la config del repo, non la copia).
    # SENZA -p: modalita' slot, come il servizio. Con -p il motore tiene lo
    # slot 0 ma suona il file indicato, quindi la stomp mostrerebbe un nome e la
    # lista un altro - un disallineamento vero, ma che dipende da come lo si
    # avvia, non dalle viste.
    motore = subprocess.Popen(
        [ENGINE], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        cwd=radice)
    web = None
    try:
        for _ in range(80):
            if os.path.exists(sock):
                break
            time.sleep(0.1)
        web = subprocess.Popen([sys.executable, SERVER], env=env,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                               cwd=REPO)
        base = "http://127.0.0.1:%d/" % porta
        for _ in range(80):
            try:
                with socket.create_connection(("127.0.0.1", porta), timeout=0.2):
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

        def pompa(secondi):
            fine = time.time() + secondi
            while time.time() < fine:
                ev = app.nextEventMatchingMask_untilDate_inMode_dequeue_(
                    0xFFFFFFFF, NSDate.dateWithTimeIntervalSinceNow_(0.05),
                    NSDefaultRunLoopMode, True)
                if ev is not None:
                    app.sendEvent_(ev)

        def js(codice, attesa=3.0):
            esito = {}
            vista.evaluateJavaScript_completionHandler_(
                codice, lambda r, e: esito.update(r=r, e=e))
            t0 = time.time()
            while time.time() - t0 < attesa and "r" not in esito:
                pompa(0.1)
            if esito.get("e") is not None:
                return "ECCEZIONE: %s" % esito["e"]
            return esito.get("r")

        def apri(percorso, secondi=3.0):
            vista.loadRequest_(NSURLRequest.requestWithURL_(
                NSURL.URLWithString_(base + percorso)))
            pompa(secondi)

        def attendi(condizione, timeout=10.0):
            fine = time.time() + timeout
            while time.time() < fine:
                if condizione():
                    return True
                pompa(0.25)
            return False

        # ── stomp ────────────────────────────────────────────────────────
        print("\nStomp")
        apri("stomp.html")
        check("si carica", js("document.readyState") == "complete")
        n = js("document.querySelectorAll('.blocco').length")
        check("sette blocchi, nell'ordine di catena", n == 7, n)
        ordine = js("[...document.querySelectorAll('.blocco')].map(e=>e.dataset.id).join(',')")
        check("ordine comp,filter,drive,mod,delay,reverb,boost",
              ordine == "comp,filter,drive,mod,delay,reverb,boost", ordine)
        # Numero e nome si leggono dal motore, non si indovinano: con `-p` lo
        # slot resta quello di partenza (0) anche se il file e' un altro.
        num = js("document.getElementById('preset-num').textContent")
        nome = str(js("document.getElementById('preset-nome').textContent") or "")
        check("mostra il numero dello slot", bool(__import__("re").match(r"^\[\d+\]$", str(num))), num)
        check("e il nome del preset in onda", nome != "" and nome != "—", nome)

        # Acceso/spento: si guarda la CLASSE, non il colore calcolato.
        check("drive parte spento",
              js("document.querySelector('[data-id=drive]').classList.contains('spento')") is True)
        js("document.querySelector('[data-id=drive]').click()")
        check("il tap sul drive lo accende",
              attendi(lambda: js("document.querySelector('[data-id=drive]')"
                                 ".classList.contains('acceso')") is True),
              js("document.querySelector('[data-id=drive]').className"))
        js("document.querySelector('[data-id=drive]').click()")
        check("e un secondo tap lo spegne",
              attendi(lambda: js("document.querySelector('[data-id=drive]')"
                                 ".classList.contains('spento')") is True))

        # Colore: spento e acceso non possono essere lo stesso colore.
        acceso_col = js("(()=>{document.querySelector('[data-id=drive]').click();"
                        "return 1})()")
        attendi(lambda: js("document.querySelector('[data-id=drive]')"
                           ".classList.contains('acceso')") is True)
        col_acceso = js("getComputedStyle(document.querySelector('[data-id=drive]'))"
                        ".backgroundColor")
        js("document.querySelector('[data-id=drive]').click()")
        attendi(lambda: js("document.querySelector('[data-id=drive]')"
                           ".classList.contains('spento')") is True)
        col_spento = js("getComputedStyle(document.querySelector('[data-id=drive]'))"
                        ".backgroundColor")
        check("acceso e spento hanno colori diversi", col_acceso != col_spento,
              [col_acceso, col_spento])

        # Il boost non e' uno slot: si accende con il comando "boost".
        prima_boost = js("document.querySelector('[data-id=boost]').className")
        js("document.querySelector('[data-id=boost]').click()")
        check("il tap sul boost cambia il suo stato",
              attendi(lambda: js("document.querySelector('[data-id=boost]').className")
                      != prima_boost),
              [prima_boost, js("document.querySelector('[data-id=boost]').className")])
        js("document.querySelector('[data-id=boost]').click()")

        # ── filter: sola rappresentazione ────────────────────────────────
        print("\nFilter di sola lettura")
        check("non ha il ruolo di pulsante",
              js("document.querySelector('[data-id=filter]').getAttribute('role')") == "status")
        check("non e' nel tab order",
              js("document.querySelector('[data-id=filter]').tabIndex") == -1)
        prima = js("document.querySelector('[data-id=filter]').className")
        js("document.querySelector('[data-id=filter]').click()")
        pompa(1.5)
        check("il tap non cambia niente",
              js("document.querySelector('[data-id=filter]').className") == prima,
              [prima, js("document.querySelector('[data-id=filter]').className")])
        # Lo stato lo comanda il pedale: il motore lo riporta comunque, e il
        # blocco lo colora. La seconda riga porta la VARIANTE, e il filter non
        # ne ha una: resta vuota.
        check("il colore segue lo stato del motore",
              js("document.querySelector('[data-id=filter]')"
                 ".classList.contains('acceso') || "
                 "document.querySelector('[data-id=filter]')"
                 ".classList.contains('spento')") is True)
        check("e la seconda riga resta vuota (nessuna variante)",
              js("document.querySelector('[data-id=filter] .stato').textContent") == "")

        # ── preset ───────────────────────────────────────────────────────
        print("\nPreset")
        apri("preset.html")
        n = js("document.querySelectorAll('.preset').length")
        check("un blocco per ogni slot (almeno 8)", isinstance(n, (int, float)) and n >= 8, n)
        check("il preset attivo e' evidenziato",
              js("document.querySelectorAll('.preset.attivo').length") == 1)
        attivo = str(js("document.querySelector('.preset.attivo .nome')"
                        ".textContent") or "")
        # Il blocco attivo deve essere quello che la stomp ha mostrato: si
        # confronta con il nome letto prima, non con "il primo della lista".
        check("ed e' lo stesso preset che mostra la stomp", attivo == nome,
              {"stomp": nome, "lista": attivo})

        # Sceglie lo slot 0 e deve finire sulla stomp con quel preset.
        js("document.querySelector('.preset[data-slot=\"0\"]').click()")
        check("dopo la scelta si arriva alla vista stomp",
              attendi(lambda: "stomp.html" in str(js("document.location.href"))),
              js("document.location.href"))
        check("e la stomp mostra il preset scelto",
              attendi(lambda: "toneking_lean" in str(
                  js("document.getElementById('preset-nome').textContent"))),
              js("document.getElementById('preset-nome').textContent"))

        # ── navigazione fra le tre viste ─────────────────────────────────
        print("\nNavigazione")
        check("la stomp ha i link a preset e alla pedaliera",
              js("!!document.querySelector('a[href=\"preset.html\"]') && "
                 "!!document.querySelector('a[href=\"index.html\"]')") is True)
        apri("preset.html")
        check("i preset hanno i link a stomp e pedaliera",
              js("!!document.querySelector('a[href=\"stomp.html\"]') && "
                 "!!document.querySelector('a[href=\"index.html\"]')") is True)
        apri("index.html")
        check("la pedaliera ha i link a preset e stomp",
              js("!!document.querySelector('a[href=\"preset.html\"]') && "
                 "!!document.querySelector('a[href=\"stomp.html\"]')") is True)

        # ── menu dei comandi del preset ──────────────────────────────────
        print("\nMenu Nuovo/Elimina/Esporta/Importa")
        def classe_menu():
            return str(js("document.getElementById('presetMenuList')"
                          ".className"))

        check("esiste il pulsante che apre il menu",
              js("!!document.getElementById('presetMenu')") is True)
        check("all'inizio e' chiuso", "open" not in classe_menu())
        js("document.getElementById('presetMenu').click(); 'ok'")
        pompa(0.5)
        check("il click lo apre", "open" in classe_menu())
        check("con le quattro voci",
              js("document.querySelectorAll('#presetMenuList .act').length") == 4)
        check("il menu resta dentro la finestra",
              js("(()=>{const r=document.getElementById('presetMenuList')"
                 ".getBoundingClientRect();"
                 "return r.left>=0 && r.top>=0 && r.right<=innerWidth && "
                 "r.bottom<=innerHeight;})()") is True)
        check("aria-expanded lo dice",
              js("document.getElementById('presetMenu')"
                 ".getAttribute('aria-expanded')") == "true")
        # Un click fuori lo chiude, altrimenti coprirebbe la pedaliera.
        js("document.body.click(); 'ok'")
        pompa(0.4)
        check("un click fuori lo chiude", "open" not in classe_menu())
        # Elimina chiede conferma: qui risponde "no" (nessun delegato che
        # confermi), quindi non deve togliere niente.
        quante = js("document.querySelectorAll('#presetselect option').length")
        js("document.getElementById('presetMenu').click(); 'ok'")
        pompa(0.3)
        js("document.getElementById('presetDelete').click(); 'ok'")
        pompa(2.5)
        check("dopo Elimina (annullato) i preset sono gli stessi",
              js("document.querySelectorAll('#presetselect option').length") == quante)
        check("il menu si e' chiuso", "open" not in classe_menu())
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
