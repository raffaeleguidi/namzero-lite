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
        self._download = download  # riferimento forte: WKDownload e' weak-driven

    @objc.typedSelector(b"v@:@@@@?<v@?@>")
    def download_decideDestinationUsingResponse_suggestedFilename_completionHandler_(
            self, _download, _response, suggested, completion):
        nome = str(suggested or "preset.json")
        base = self.download_dir or os.path.expanduser("~/Downloads")
        # Nome libero: non si sovrascrive un file esistente senza dirlo. Il
        # salvataggio vero e proprio lo fa WebKit sul percorso che diamo qui.
        destinazione = os.path.join(base, nome)
        radice, est = os.path.splitext(destinazione)
        n = 2
        while os.path.exists(destinazione) and n < 1000:
            destinazione = "%s-%d%s" % (radice, n, est)
            n += 1
        completion(NSURL.fileURLWithPath_(destinazione))

    @objc.typedSelector(b"v@:@")
    def downloadDidFinish_(self, download):
        try:
            nome = download.originalRequest().URL().lastPathComponent()
        except Exception:
            nome = "file"
        if self.on_download_done is not None:
            try:
                self.on_download_done(str(nome))
            except Exception:
                pass


def install(view, download_dir=None, on_download_done=None):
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
    view.setUIDelegate_(delegati)
    view.setNavigationDelegate_(delegati)
    return delegati
