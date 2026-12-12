"""Delegate WKWebView per namzero-lite: dialoghi, file e download.

Perche' esiste
--------------
WKWebView non mostra da sola i dialoghi di JavaScript: ``alert()``,
``confirm()`` e ``prompt()`` passano da ``WKUIDelegate``, e senza un delegato
WebKit li chiude subito rispondendo "annulla". Il risultato, in una app
macOS senza delegato, e' che i pulsanti che chiedono conferma o un nome
sembrano rotti: si preme, non compare niente e non succede niente. Misurato
sul campo: senza delegato ``confirm()`` torna ``false`` e ``prompt()`` torna
``null``.

Lo stesso vale per due cose che la UI usa:
  * ``<input type=file>`` (pulsante "Importa"): senza
    ``webView:runOpenPanelWithParameters:...`` il pannello non si apre;
  * ``<a download>`` (pulsante "Esporta"): senza un delegato di download il
    file non viene salvato da nessuna parte.

Un solo oggetto fa da delegato di tutti e tre i protocolli, ma WebKit tiene
i riferimenti DEBOLI: ``install()`` restituisce l'oggetto, e il chiamante
deve tenerlo vivo (il launcher lo mette in un attributo). Se lo si dimentica, il delegato sparisce
e si torna al comportamento senza delegato, che e' silenzioso: e' il tipo di
errore che non si nota finche' non si preme il pulsante giusto.

Perche' ``objc.typedSelector``
------------------------------
PyObjC non ha i metadati dei block di WebKit (``objc.protocolNamed(
"WKUIDelegate")`` non esiste): senza firma esplicita chiamare il completion
handler fallisce con "cannot call block without a signature". Il ``<...>``
in coda alla firma dichiara la firma del block stesso, ed e' quello che
rende il delegato utilizzabile.
"""

from __future__ import annotations

import os

import objc
from AppKit import (
    NSAlert,
    NSAlertFirstButtonReturn,
    NSAlertSecondButtonReturn,
    NSApp,
    NSOpenPanel,
    NSSavePanel,
    NSTextField,
)
from Foundation import NSObject, NSURL
from WebKit import (
    WKDownload,
    WKNavigationActionPolicyAllow,
    WKNavigationActionPolicyDownload,
    WKNavigationResponsePolicyAllow,
    WKNavigationResponsePolicyDownload,
)

_BUTTONS = ("OK", "Annulla")


class WebKitDelegates(NSObject):
    """Dialoghi JS, pannello file e salvataggio dei download.

    I protocolli (WKUIDelegate, WKNavigationDelegate, WKDownloadDelegate) NON
    sono dichiarati fra le basi: PyObjC li validerebbe contro i suoi metadati,
    che non conoscono la firma dei block, e rifiuterebbe proprio la firma
    esplicita che serve a chiamarli. A WebKit la conformita' non interessa -
    cerca i selettori - quindi si dichiara la firma e si va avanti.


    ``download_dir`` e' dove finiscono i file esportati. Il valore arriva dal
    launcher (``~/Downloads``); e' un attributo Python, non ObjC, quindi non
    compare nella firma dei metodi.
    """

    download_dir = None
    # Callback opzionale (funzione Python) chiamata a fine download, per un
    # messaggio nella UI. None = solo il file.
    on_download_done = None
    # Callback opzionale per gli errori di download: riceve (nome, messaggio).
    on_download_failed = None
    # Come si sceglie il file: callable(nome_suggerito) -> percorso oppure
    # None per annullare. Il default apre un NSSavePanel; i test ne mettono
    # uno che risponde da solo, altrimenti resterebbero appesi su una finestra
    # modale che nessuno clicca.
    choose_destination = None
    # Stessa cosa per l'import: callable(parameters) -> lista di percorsi, o
    # None per annullare. Il default apre un NSOpenPanel. Serve ai test, che
    # non possono cliccare dentro un pannello modale.
    choose_file = None

    # ── alert / confirm / prompt ──────────────────────────────────────────

    @objc.typedSelector(b"v@:@@@@?<v@?>")
    def webView_runJavaScriptAlertPanelWithMessage_initiatedByFrame_completionHandler_(
            self, _webview, message, _frame, completion):
        alert = NSAlert.alloc().init()
        alert.setMessageText_("namzero-lite")
        alert.setInformativeText_(str(message))
        alert.addButtonWithTitle_("OK")
        alert.runModal()
        completion()

    @objc.typedSelector(b"v@:@@@@?<v@?c>")
    def webView_runJavaScriptConfirmPanelWithMessage_initiatedByFrame_completionHandler_(
            self, _webview, message, _frame, completion):
        alert = NSAlert.alloc().init()
        alert.setMessageText_("namzero-lite")
        alert.setInformativeText_(str(message))
        # Ordine dei bottoni: il primo e' quello "sicuro" per la UI (OK =
        # procedi), ma il tasto Invio deve dare il default di sistema. La UI
        # chiede conferma per azioni distruttive, quindi il default e'
        # "Annulla": cosi' un Invio distratto non cancella un preset.
        alert.addButtonWithTitle_(_BUTTONS[0])
        alert.addButtonWithTitle_(_BUTTONS[1])
        alert.setAlertStyle_(1)  # NSAlertStyleWarning
        alert.buttons().objectAtIndex_(1).setKeyEquivalent_("\r")
        esito = alert.runModal() == NSAlertFirstButtonReturn
        completion(bool(esito))

    @objc.typedSelector(b"v@:@@@@@?<v@?@>")
    def webView_runJavaScriptTextInputPanelWithPrompt_defaultText_initiatedByFrame_completionHandler_(
            self, _webview, prompt, default_text, _frame, completion):
        alert = NSAlert.alloc().init()
        alert.setMessageText_(str(prompt))
        campo = NSTextField.alloc().initWithFrame_(((0, 0), (260, 24)))
        if default_text:
            campo.setStringValue_(str(default_text))
        alert.setAccessoryView_(campo)
        alert.addButtonWithTitle_("OK")
        alert.addButtonWithTitle_("Annulla")
        alert.window().setInitialFirstResponder_(campo)
        ok = alert.runModal() == NSAlertFirstButtonReturn
        completion(str(campo.stringValue()) if ok else None)

    # ── pannello di scelta file (input type=file) ─────────────────────────

    @objc.typedSelector(b"v@:@@@@?<v@?@>")
    def webView_runOpenPanelWithParameters_initiatedByFrame_completionHandler_(
            self, _webview, parameters, _frame, completion):
        scelta = self.choose_file
        if scelta is not None:
            percorsi = scelta(parameters)
            if not percorsi:
                completion(None)
                return
            completion([NSURL.fileURLWithPath_(str(p)) for p in percorsi])
            return

        panel = NSOpenPanel.alloc().init()
        panel.setCanChooseFiles_(True)
        panel.setCanChooseDirectories_(False)
        panel.setAllowsMultipleSelection_(False)
        # Le estensioni accettate vengono dall'attributo accept dell'input.
        # Su macOS 11+ sono UTType, prima erano stringhe: si prova il primo e
        # si ripiega sull'altro, senza rompere se la proprieta' non c'e'.
        tipi = None
        try:
            if parameters.respondsToSelector_("allowedContentTypes"):
                tipi = parameters.allowedContentTypes()
        except Exception:
            tipi = None
        if tipi:
            try:
                panel.setAllowedContentTypes_(tipi)
            except Exception:
                pass
        if panel.runModal() != 1:  # NSModalResponseOK
            completion(None)
            return
        urls = panel.URLs()
        completion(list(urls) if urls is not None else None)

    # ── download (pulsante "Esporta") ────────────────────────────────────

    @objc.typedSelector(b"v@:@@@?<v@?q>")
    def webView_decidePolicyForNavigationAction_decisionHandler_(
            self, webview, action, decision):
        # Un <a download> arriva qui con shouldPerformDownload = YES. Senza
        # questa risposta WebKit naviga al JSON al posto della pagina, oppure
        # non fa niente: in entrambi i casi "Esporta" non esporta.
        try:
            vuole_scaricare = bool(action.shouldPerformDownload())
        except Exception:
            vuole_scaricare = False
        if vuole_scaricare:
            decision(WKNavigationActionPolicyDownload)
            return
        decision(WKNavigationActionPolicyAllow)

    @objc.typedSelector(b"v@:@@@?<v@?q>")
    def webView_decidePolicyForNavigationResponse_decisionHandler_(
            self, webview, response, decision):
        # Un attachment (Content-Disposition) va scaricato, non mostrato.
        try:
            mime = response.response().MIMEType() or ""
        except Exception:
            mime = ""
        if "json" in str(mime).lower():
            decision(WKNavigationResponsePolicyDownload)
            return
        decision(WKNavigationResponsePolicyAllow)

    @objc.typedSelector(b"v@:@@@")
    def webView_navigationAction_didBecomeDownload_(self, _webview, _action, download):
        self._adopt(download)

    @objc.typedSelector(b"v@:@@@")
    def webView_navigationResponse_didBecomeDownload_(self, _webview, _response, download):
        self._adopt(download)

    @objc.python_method
    def _adopt(self, download: WKDownload) -> None:
        download.setDelegate_(self)
        # Riferimenti forti per TUTTI i download in corso, non uno solo: con
        # un attributo singolo il secondo download sovrascriveva il primo, e
        # il primo poteva essere deallocato a meta' (sintomo: "a volte non
        # scarica").
        if not hasattr(self, "_attivi"):
            self._attivi = []
        self._attivi.append(download)

    # Firma: il selettore ha quattro colonne e PyObjC vuole un tipo per
    # colonna; il block si dichiara in coda a `<...>`. Scritta cosi' PyObjC
    # accetta il metodo e chiama il completion handler (verificato: con una
    # firma piu' corta il caricamento del modulo fallisce con "expects N
    # arguments").
    @objc.typedSelector(b"v@:@@@@?<v@?@>")
    def download_decideDestinationUsingResponse_suggestedFilename_completionHandler_(
            self, _download, _response, suggested, completion):
        nome = str(suggested or "preset.json")
        scelta = self.choose_destination
        if scelta is not None:
            destinazione = scelta(nome)
        else:
            destinazione = self._save_panel(nome)
        if not destinazione:
            # Annullato dall'utente: WebKit annulla il download. Va detto a
            # WebKit con None, non con un percorso vuoto.
            completion(None)
            return
        completion(NSURL.fileURLWithPath_(str(destinazione)))

    @objc.python_method
    def _save_panel(self, nome):
        """NSSavePanel con il nome suggerito, partendo da ~/Downloads."""
        panel = NSSavePanel.alloc().init()
        panel.setNameFieldStringValue_(nome)
        panel.setCanCreateDirectories_(True)
        base = self.download_dir or os.path.expanduser("~/Downloads")
        try:
            if not os.path.isdir(base):
                os.makedirs(base, exist_ok=True)
            panel.setDirectoryURL_(NSURL.fileURLWithPath_(base))
        except OSError:
            pass
        # runModal, non beginSheet: il delegato non ha un riferimento alla
        # finestra e il pannello deve bloccare finche' l'utente non sceglie.
        if panel.runModal() != 1:  # NSModalResponseOK
            return None
        url = panel.URL()
        return url.path() if url is not None else None

    @objc.typedSelector(b"v@:@")
    def downloadDidFinish_(self, download):
        nome = self._nome(download)
        self._rilascia(download)
        if self.on_download_done is not None:
            try:
                self.on_download_done(nome)
            except Exception:
                pass

    @objc.typedSelector(b"v@:@@@")
    def download_didFailWithError_resumeData_(self, download, error, _resume):
        # Senza questo, un download fallito (destinazione non scrivibile,
        # spazio finito, annullato) non lasciava traccia e il file "non
        # compariva" senza dire perche'.
        nome = self._nome(download)
        self._rilascia(download)
        if self.on_download_failed is not None:
            try:
                self.on_download_failed(nome, str(error))
            except Exception:
                pass

    @objc.python_method
    def _nome(self, download):
        try:
            return str(download.originalRequest().URL().lastPathComponent())
        except Exception:
            return "file"

    @objc.python_method
    def _rilascia(self, download):
        # WKDownload puo' arrivare qui senza essere nella lista (annullato
        # prima di _adopt): si toglie solo se c'e'.
        try:
            self._attivi = [d for d in self._attivi if d is not download]
        except Exception:
            pass


def install(view, download_dir=None, on_download_done=None, on_download_failed=None,
            choose_destination=None, choose_file=None):
    """Aggancia i delegate alla vista e RESTITUISCE l'oggetto da tenere vivo.

    WebKit tiene ``UIDelegate`` e ``navigationDelegate`` come riferimenti
    deboli: se il valore di ritorno non viene conservato, il delegato muore
    alla prima garbage collection e si torna al comportamento silenzioso
    (confirm -> false). Il chiamante deve salvarlo, per esempio in
    ``self._webview_delegates``.
    """
    delegati = WebKitDelegates.alloc().init()
    delegati.download_dir = download_dir or os.path.expanduser("~/Downloads")
    delegati.on_download_done = on_download_done
    delegati.on_download_failed = on_download_failed
    delegati.choose_destination = choose_destination
    delegati.choose_file = choose_file
    view.setUIDelegate_(delegati)
    view.setNavigationDelegate_(delegati)
    return delegati
