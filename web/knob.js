/* knob.js — potenziometro rotativo riusabile.
 *
 * POC 2026-12-07: sostituisce <input type="range"> con una manopola disegnata
 * in SVG, con la stessa "faccia" di un pot vero (corsa 270 gradi, indicatore,
 * arco del valore). Nessuna dipendenza, nessuna build: si carica con
 * <script src="knob.js"> e si usa con makeKnob({...}).
 *
 * Perche' un componente e non cinque copie: la pagina ha cinque punti in cui
 * nasce uno slider (manopole dei pedali, gate, boost, EQ, volume) e ognuno
 * aveva la sua formattazione, il suo debounce e le sue regole. Qui la
 * meccanica sta in un posto solo; il chiamante dice solo min/max/step e cosa
 * fare quando il valore cambia.
 *
 * Contratto, ed e' la parte che conta per la riusabilita':
 *
 *   const k = makeKnob({min, max, step, value, unit, label, taper, onInput, onCommit});
 *   k.root    // elemento da mettere nel DOM (contiene manopola, etichetta, valore)
 *   k.input   // <input type="range"> vero, invisibile: k.input.value funziona
 *             // come prima, quindi markHeld()/isHeld() e i cicli di sync che
 *             // gia' esistono continuano a funzionare senza modifiche
 *   k.output  // l'elemento <output> con il numero formattato
 *   k.dial    // l'SVG: e' QUESTO che riceve pointerdown, quindi markHeld()
 *             // va chiamato con (k.input, k.dial)
 *
 * Il valore resta in un input range nascosto, non in una variabile: cosi' la
 * tastiera (frecce, Home/End, PageUp/PageDown) funziona col comportamento
 * nativo del browser, l'accessibilita' e' quella di un controllo standard e
 * l'eco di stato del motore puo' scrivere k.input.value come faceva prima.
 *
 * Interazione: trascinamento verticale (Shift = fine, 1/5 della corsa),
 * frecce da tastiera, doppio click = valore di default se `def` c'e'.
 * La rotella NON cambia il valore: scorre la pedaliera (web/scroll.js).
 */
(function (global) {
  "use strict";

  var NS = "http://www.w3.org/2000/svg";
  var SWEEP = 270;      // gradi di corsa utile, come un pot reale
  var DRAG_PX = 200;    // pixel di trascinamento verticale per l'intera corsa
  var FINE = 0.22;      // moltiplicatore con Shift premuto

  function clamp(v, lo, hi) { return v < lo ? lo : (v > hi ? hi : v); }

  function node(tag, attrs) {
    var n = document.createElementNS(NS, tag);
    if (attrs) {
      for (var k in attrs) {
        if (Object.prototype.hasOwnProperty.call(attrs, k)) n.setAttribute(k, attrs[k]);
      }
    }
    return n;
  }

  // Angolo 0 = in alto, positivo in senso orario. In SVG y cresce verso il
  // basso, quindi la conversione e' (sin, -cos).
  function point(deg, r) {
    var rad = (deg - 90) * Math.PI / 180;
    return [50 + r * Math.cos(rad), 50 + r * Math.sin(rad)];
  }

  function makeKnob(opts) {
    var o = opts || {};
    var step = +o.step || 0;
    var cfg = {
      min: +o.min,
      max: +o.max,
      step: step,
      unit: o.unit || "",
      label: o.label || "",
      // Il taper conta piu' della grafica: un pot lineare su 0.05..10 Hz rende
      // inutilizzabile mezza corsa. Con "log" la stessa corsa si distribuisce
      // come l'orecchio (frequenze, tempi).
      taper: (o.taper === "log" && +o.min > 0) ? "log" : "lin",
      bipolar: (o.bipolar != null) ? !!o.bipolar : (+o.min < 0 && +o.max > 0),
      decimals: (o.decimals != null) ? +o.decimals : (step && step < 0.1 ? 2 : 1),
      size: +o.size || 46,
      accent: o.accent || "#4fd1c5",
      def: o.def
    };

    // ── valore <-> posizione ───────────────────────────────────────────────
    function snap(v) {
      v = clamp(v, cfg.min, cfg.max);
      if (cfg.step > 0) {
        v = cfg.min + Math.round((v - cfg.min) / cfg.step) * cfg.step;
        v = clamp(v, cfg.min, cfg.max);
        v = +v.toFixed(6);   // 0.30000000000000004 non e' un valore audio
      }
      return v;
    }
    function norm(v) {
      v = clamp(+v, cfg.min, cfg.max);
      if (cfg.taper === "log") return Math.log(v / cfg.min) / Math.log(cfg.max / cfg.min);
      return (v - cfg.min) / (cfg.max - cfg.min);
    }
    function denorm(t) {
      t = clamp(t, 0, 1);
      if (cfg.taper === "log") return snap(cfg.min * Math.pow(cfg.max / cfg.min, t));
      return snap(cfg.min + (cfg.max - cfg.min) * t);
    }

    // ── struttura ─────────────────────────────────────────────────────────
    var root = document.createElement("div");
    root.className = "knob pot";

    var dial = node("svg", {
      viewBox: "0 0 100 100",
      width: cfg.size,
      height: cfg.size,
      "class": "dial",
      role: "presentation",
      "aria-hidden": "true"
    });

    var track = node("circle", {
      cx: 50, cy: 50, r: 45, "class": "track",
      "stroke-dasharray": (2 * Math.PI * 45 * SWEEP / 360) + " " + (2 * Math.PI * 45)
    });
    // Il track disegnato come arco: dasharray fa vedere solo i 270 gradi utili.
    // Il cerchio comincia alle 3 e gira in senso orario, quindi la rotazione
    // che mette il "buco" in basso (fra -135 e +135 gradi dalla cima) e' +135:
    // con -135 la parte vuota finiva in alto, sopra l'indicatore.
    track.setAttribute("transform", "rotate(135 50 50)");

    var arc = node("path", { "class": "arc" });
    var body = node("circle", { cx: 50, cy: 50, r: 34, "class": "body" });
    var face = node("circle", { cx: 50, cy: 50, r: 29, "class": "face" });
    var ribs = node("circle", {
      cx: 50, cy: 50, r: 29, "class": "ribs", "stroke-dasharray": "2 3"
    });
    var ptr = node("line", {
      x1: 50, y1: 22, x2: 50, y2: 36, "class": "ptr",
      "stroke-linecap": "round"
    });
    var cap = node("circle", { cx: 50, cy: 50, r: 4, "class": "cap" });

    dial.appendChild(track);
    dial.appendChild(arc);
    dial.appendChild(body);
    dial.appendChild(face);
    dial.appendChild(ribs);
    dial.appendChild(ptr);
    dial.appendChild(cap);

    var out = document.createElement("output");
    var lab = document.createElement("span");
    lab.className = "lab";
    lab.textContent = cfg.label;

    // L'input vero. Visivamente invisibile ma presente: prende il fuoco da
    // tastiera ed e' la sorgente di verita' del valore.
    var input = document.createElement("input");
    input.type = "range";
    input.min = cfg.min;
    input.max = cfg.max;
    if (cfg.step > 0) input.step = cfg.step;
    input.value = (o.value != null) ? snap(+o.value) : snap(cfg.min);
    input.className = "knob-input";
    input.setAttribute("aria-label", cfg.label || "valore");
    input.title = (cfg.label ? cfg.label + " " : "") + "trascina, rotella o frecce (Shift = fine)";

    root.appendChild(dial);
    root.appendChild(lab);
    root.appendChild(out);
    root.appendChild(input);

    // ── disegno ───────────────────────────────────────────────────────────
    function fmt(v) { return (+v).toFixed(cfg.decimals) + cfg.unit; }

    function arcPath(t) {
      var zero = cfg.bipolar ? norm(0) : 0;
      var a0 = -SWEEP / 2 + zero * SWEEP;
      var a1 = -SWEEP / 2 + t * SWEEP;
      if (Math.abs(a1 - a0) < 0.4) return "";
      var p0 = point(a0, 45), p1 = point(a1, 45);
      var large = Math.abs(a1 - a0) > 180 ? 1 : 0;
      var sweep = a1 >= a0 ? 1 : 0;
      return "M " + p0[0].toFixed(2) + " " + p0[1].toFixed(2) +
             " A 45 45 0 " + large + " " + sweep + " " +
             p1[0].toFixed(2) + " " + p1[1].toFixed(2);
    }

    function draw() {
      var v = +input.value;
      var t = norm(v);
      arc.setAttribute("d", arcPath(t));
      arc.style.stroke = cfg.accent;
      ptr.setAttribute("transform", "rotate(" + (-SWEEP / 2 + t * SWEEP).toFixed(2) + " 50 50)");
      out.textContent = fmt(v);
      root.setAttribute("aria-valuetext", fmt(v));
    }

    // Chi scrive input.value da fuori (l'eco dello stato del motore, nei cicli
    // di sync gia' esistenti) deve anche ridisegnare. Si intercetta la
    // proprieta' sull'istanza: il resto del codice continua a usare `value`
    // come su un range nativo.
    var valueDesc = Object.getOwnPropertyDescriptor(global.HTMLInputElement.prototype, "value");
    try {
      Object.defineProperty(input, "value", {
        configurable: true,
        get: function () { return valueDesc.get.call(this); },
        set: function (v) { valueDesc.set.call(this, v); draw(); }
      });
    } catch (e) {
      // Se il browser non lo permette resta k.set(v): la manopola funziona
      // lo stesso, si perde solo la scorciatoia.
    }

    function emit(kind, v) {
      if (kind === "input" && api && typeof api.onInput === "function") api.onInput(v);
      if (kind === "commit" && api && typeof api.onCommit === "function") api.onCommit(v);
    }

    // Un solo punto di scrittura: snap, disegno, callback.
    function setValue(v, kind) {
      var nv = snap(v);
      if (nv !== +input.value) input.value = nv;   // passa dal setter: ridisegna
      draw();
      emit(kind, nv);
      return nv;
    }

    // ── puntatore ─────────────────────────────────────────────────────────
    var drag = null;

    function onDown(e) {
      if (e.button != null && e.button > 0) return;   // tasto destro: menu
      e.preventDefault();
      drag = { y: e.clientY, t: norm(+input.value) };
      if (dial.setPointerCapture) {
        try { dial.setPointerCapture(e.pointerId); } catch (err) { /* no-op */ }
      }
      document.body.classList.add("knob-dragging");
      // Il "preso" per markHeld arriva da questo evento, che pero' avviene
      // sull'SVG: per questo markHeld accetta un secondo elemento.
      setValue(+input.value, "input");
    }

    function onMove(e) {
      if (!drag) return;
      e.preventDefault();
      var dy = drag.y - e.clientY;
      var span = DRAG_PX * (e.shiftKey ? FINE : 1);
      setValue(denorm(drag.t + dy / span), "input");
    }

    function onUp(e) {
      if (!drag) return;
      drag = null;
      document.body.classList.remove("knob-dragging");
      if (dial.releasePointerCapture && e && e.pointerId != null) {
        try { dial.releasePointerCapture(e.pointerId); } catch (err) { /* no-op */ }
      }
      emit("commit", +input.value);
    }

    dial.addEventListener("pointerdown", onDown);
    dial.addEventListener("pointermove", onMove);
    dial.addEventListener("pointerup", onUp);
    dial.addEventListener("pointercancel", onUp);

    // Nessun listener sulla rotella: di proposito. La rotella serve a spostare
    // la pedaliera (web/scroll.js), non a regolare le manopole. Con un mouse
    // normale, passare sopra un pedale mentre si scorre cambierebbe un
    // parametro senza volerlo: qui il valore si cambia trascinando, con le
    // frecce o con doppio click, e basta.

    // Doppio click: torna al default dello slot, come "azzera" su un pedale.
    dial.addEventListener("dblclick", function (e) {
      e.preventDefault();
      if (cfg.def == null) return;
      setValue(+cfg.def, "input");
      emit("commit", +input.value);
    });

    // Tastiera nativa sull'input (frecce, Home/End): il valore lo cambia il
    // browser, qui si ridisegna e si inoltra l'evento a chi ascolta.
    input.addEventListener("input", function () { draw(); emit("input", +input.value); });
    input.addEventListener("change", function () { draw(); emit("commit", +input.value); });
    input.addEventListener("focus", function () { root.classList.add("focus"); });
    input.addEventListener("blur", function () { root.classList.remove("focus"); });

    draw();

    // Le callback si leggono da qui e non dagli opts: il chiamante le assegna
    // dopo la costruzione (k.onInput = ...) perche' spesso deve nominare k
    // dentro la callback stessa.
    var api = {
      root: root,
      dial: dial,
      input: input,
      output: out,
      label: lab,
      onInput: (typeof o.onInput === "function") ? o.onInput : null,
      onCommit: (typeof o.onCommit === "function") ? o.onCommit : null,
      set: function (v) { return setValue(v, "external"); },
      config: cfg
    };
    return api;
  }

  global.makeKnob = makeKnob;
})(window);
