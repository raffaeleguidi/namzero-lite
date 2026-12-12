// Ponte live verso il motore, condiviso da stomp.html e preset.html.
//
// Fa tre cose, una volta sola invece che in ogni pagina:
//   1. si iscrive a /api/events (SSE) e ricade sul poll di /api/state se SSE
//      non c'e' o cade (stessa regola di index.html);
//   2. manda comandi su /api/cmd e restituisce lo stato che il server rimanda
//      (il server sa gia' aspettare il re-exec: vedi ctl() in server.py);
//   3. dice alla pagina quando il motore non risponde, invece di lasciare
//      schermate vuote senza spiegazione.
//
// Non si occupa del disegno: le viste registrano `onState(fn)` e decidono loro.
"use strict";

(function () {
  var stato = null;
  var ascoltatori = [];
  var banner = null;

  function mostraAvviso(testo) {
    if (!banner) {
      banner = document.getElementById("conn-banner");
    }
    if (!banner) return;
    if (!testo) {
      banner.classList.add("hidden");
      return;
    }
    banner.textContent = testo;
    banner.classList.remove("hidden");
  }

  function pubblica(st) {
    stato = st;
    for (var i = 0; i < ascoltatori.length; i++) {
      try { ascoltatori[i](st); } catch (e) { /* una vista rotta non ferma le altre */ }
    }
  }

  function onState(fn) {
    ascoltatori.push(fn);
    if (stato) fn(stato);
  }

  function refresh() {
    return fetch("/api/state", { cache: "no-store" })
      .then(function (r) { return r.json(); })
      .then(function (j) {
        if (j && !j.error) { mostraAvviso(""); pubblica(j); return j; }
        mostraAvviso("motore non raggiungibile: " + ((j && j.error) || "nessuna risposta"));
        return null;
      })
      .catch(function (e) {
        mostraAvviso("motore non raggiungibile: " + e);
        return null;
      });
  }

  // Il server risponde con lo stato DOPO il comando (e aspetta il re-exec):
  // quello che torna e' gia' la verita' nuova, quindi si pubblica subito e non
  // si aspetta il prossimo evento SSE.
  function send(cmd) {
    return fetch("/api/cmd", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(cmd),
    })
      .then(function (r) { return r.json(); })
      .then(function (j) {
        if (j && !j.error) { mostraAvviso(""); pubblica(j); }
        else mostraAvviso("comando rifiutato: " + ((j && j.error) || "?"));
        return j;
      })
      .catch(function (e) {
        mostraAvviso("motore non raggiungibile: " + e);
        return null;
      });
  }

  // ── SSE con ricaduta sul poll ─────────────────────────────────────────
  var es = null;
  var esOk = false;
  var retryTimer = null;
  var pollTimer = null;

  function pollLoop() {
    if (pollTimer) return;
    pollTimer = setInterval(function () {
      // Con SSE aperto non serve: gli eventi arrivano da soli.
      if (!esOk) refresh();
    }, 1000);
  }

  function riconnetti() {
    if (retryTimer) return;
    retryTimer = setTimeout(function () { retryTimer = null; connetti(); }, 1500);
  }

  function connetti() {
    if (typeof EventSource === "undefined") { pollLoop(); return; }
    if (es) { try { es.close(); } catch (e) {} es = null; }
    try { es = new EventSource("/api/events"); }
    catch (e) { riconnetti(); return; }
    es.onopen = function () { esOk = true; mostraAvviso(""); };
    es.onmessage = function (ev) {
      esOk = true;
      try {
        var st = JSON.parse(ev.data);
        if (st && !st.error) { mostraAvviso(""); pubblica(st); }
      } catch (e) { /* evento rotto: si ignora, arriva il prossimo */ }
    };
    es.onerror = function () {
      esOk = false;
      // CLOSED: il browser ha smesso di ritentare (server caduto), va ricreato.
      if (es && es.readyState === EventSource.CLOSED) riconnetti();
    };
  }

  window.nzLive = {
    onState: onState,
    send: send,
    refresh: refresh,
    state: function () { return stato; },
  };

  refresh();
  connetti();
  pollLoop();
})();
