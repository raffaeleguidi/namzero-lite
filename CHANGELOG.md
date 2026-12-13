# Changelog

Le release sono su <https://github.com/raffaeleguidi/namzero-lite/releases>.
Qui c'è la sintesi: i dettagli (misure, motivazioni, limiti noti) stanno nelle
note di ogni release.

Formato: [Keep a Changelog](https://keepachangelog.com/it/1.1.0/), versioni
[SemVer](https://semver.org/lang/it/).

## [0.3.0] — 2026-12-13

Prima release con le **viste per suonare**, un effetto nuovo e i pulsanti dei
preset che funzionano nell'app macOS.

### Aggiunto

- **Chorus** nello slot Mod, ispirato al BOSS CE-2: due linee di ritardo in
  antifase, 6 ms di pre-delay con corsa ±3,5 ms, nessuna retroazione. Tipo in
  fondo alla tabella: gli indici dei quattro tipi storici (e quindi i LED della
  G-Board) non cambiano.
- Vista **Stomp**: un blocco per effetto della catena (Comp, Filter, Drive,
  Mod, Delay, Reverb, Boost), spenti nello stesso colore molto desaturato, tap
  per accendere/spegne, variante attiva sotto il nome (`klon`, `chorus`,
  `ping-pong`…). Filter è solo indicatore: si accende con l'auto-engage.
- Vista **Preset**: tutti gli slot a blocchi con numero e nome, quello in onda
  riempito d'accento; sceglierne uno cambia preset e porta alla Stomp.
- Menu **⋯** nella pedaliera per Nuovo / Elimina / Esporta / Importa: su
  schermi stretti i quattro pulsanti non ci stavano sulla riga.

### Corretto

- **macOS, i quattro pulsanti dei preset non facevano niente**: la WKWebView
  non aveva un `WKUIDelegate`, quindi WebKit chiudeva da sola `confirm()` e
  `prompt()` con "annulla". Ora ci sono i dialoghi veri, il pannello di scelta
  file (Importa) e quello di salvataggio (Esporta, in `~/Downloads`).
- **La rotella restava a schermo** dopo Esporta: `web/ui.js` la mostrava su
  ogni `<a href>`, e un `<a download>` non naviga.
- **Esporta a volte non scaricava** (cache sull'URL e un solo riferimento al
  download in corso) e il nuovo preset **nasceva in fondo** alla lista invece
  che accanto all'originale.
- **Windows, la UI non comandava il motore**: il Python ufficiale non espone
  `AF_UNIX` (CPython compila `_socket` con `_WIN32_WINNT = Windows 8`). Il
  canale di controllo su Windows ora è TCP su `127.0.0.1` con porta effimera.
  Era già uscita come 0.2.3, solo Windows.
- Un tipo nuovo che nessuno aggiornava nei tre elenchi (motore, menu della UI,
  validazione del server) ora fa fallire `ctest` invece di sparire in silenzio;
  `--print-config` stampa il tipo vero invece di "tremolo" per ogni tipo non
  elencato.

### Noto

- Windows: provato sotto Wine e in end-to-end con la UI, non su Windows vero.
- Linux desktop (GTK): *Esporta* probabilmente non salva (WebKitGTK senza
  gestore di download). Non verificato.

## [0.2.3] — 2026-12-13

Solo Windows. Il canale di controllo passa da AF_UNIX a **TCP su `127.0.0.1`**,
con la porta scritta in `%TEMP%`: la UI può finalmente comandare il motore
(cambio preset, Applica audio, Salva opzioni, tuner, looper). Linux e macOS
invariati.

## [0.2.2] — 2026-12-09

Controllo MIDI della pedaliera: mappature che non si potevano togliere,
doppioni che spegnevano un comando in silenzio, LED che accendevano il tasto
sbagliato (ora la nota viene dalla riga mappata, non dall'indice del tipo).

## [0.2.1] — 2026-12-08

- **Un set di parametri per ogni variante** di mod/drive/delay: cambiando tipo
  il motore applica i default di quel tipo, `↺` resetta solo la variante
  attiva, il salvataggio scrive tutti i set. I preset vecchi suonano uguali.
- **Windows**, come pacchetto portabile (motore nativo WASAPI + UI nel browser,
  nessuna installazione).
- UI: manopole (`web/knob.js`), scorrimento della pedaliera con la rotella,
  tabella MIDI con *learn* e trigger da CC o Program Change, elenco device
  audio dal motore.
- Motore: `level_db` per compensare i tipi di mod che perdono livello, gate
  globale con release lungo, statistiche dei glitch.

## [0.2.0] — 2026-12-08

Prima release multipiattaforma: Raspberry Pi (arm64) e Linux desktop (amd64)
come pacchetti `.deb` con modalità desktop/servizio, macOS come `.app`.

[0.3.0]: https://github.com/raffaeleguidi/namzero-lite/releases/tag/0.3.0
[0.2.3]: https://github.com/raffaeleguidi/namzero-lite/releases/tag/0.2.3
[0.2.2]: https://github.com/raffaeleguidi/namzero-lite/releases/tag/0.2.2
[0.2.1]: https://github.com/raffaeleguidi/namzero-lite/releases/tag/0.2.1
[0.2.0]: https://github.com/raffaeleguidi/namzero-lite/releases/tag/0.2.0
