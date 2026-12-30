// Prova del componente web/knob.js senza browser.
//
// Perche' esiste: la manopola e' geometria (angoli, archi, taper) e un
// contratto (k.input.value si legge e si scrive come su un range nativo).
// Sono le due cose che si possono sbagliare in silenzio: la pagina si apre,
// la manopola si disegna e il valore va a finire nel posto sbagliato.
// Qui si verifica la matematica con un DOM finto, senza socket e senza GUI.
"use strict";

const fs = require("fs");
const path = require("path");

// ── DOM minimo ─────────────────────────────────────────────────────────────
class StubEl {
  constructor(tag) {
    this.tagName = tag;
    this.children = [];
    this.attrs = {};
    this.style = {};
    this.listeners = {};
    this.textContent = "";
    this.className = "";
    this.classList = {
      add: () => {},
      remove: () => {},
      toggle: () => {},
    };
  }
  setAttribute(k, v) { this.attrs[k] = String(v); }
  getAttribute(k) { return this.attrs[k]; }
  appendChild(c) { this.children.push(c); return c; }
  addEventListener(ev, fn) { (this.listeners[ev] || (this.listeners[ev] = [])).push(fn); }
  dispatch(ev, extra) {
    const l = this.listeners[ev];
    const e = Object.assign({ preventDefault() {}, pointerId: 1, clientY: 0, button: 0 }, extra || {});
    if (l) l.forEach(fn => fn(e));
  }
}

// Input con la stessa forma di HTMLInputElement: la proprieta' value sta sul
// prototipo, che e' quello che knob.js intercetta.
class StubInput extends StubEl {
  constructor() { super("input"); this._value = ""; }
}
Object.defineProperty(StubInput.prototype, "value", {
  configurable: true,
  get() { return this._value; },
  set(v) { this._value = String(v); }
});

global.HTMLInputElement = StubInput;
global.document = {
  createElement(tag) { return tag === "input" ? new StubInput() : new StubEl(tag); },
  createElementNS(_ns, tag) { return new StubEl(tag); },
  body: { classList: { add() {}, remove() {} } },
};
global.window = global;
global.performance = { now: () => 0 };
global.HTMLInputElement = StubInput;

const src = fs.readFileSync(path.join(__dirname, "..", "web", "knob.js"), "utf8");
new Function("window", src)(global);
const makeKnob = global.makeKnob;

// ── asserzioni ─────────────────────────────────────────────────────────────
let fail = 0;
function check(cond, msg) {
  if (!cond) { console.error("FAIL: " + msg); fail++; }
}
function near(a, b, eps, msg) {
  check(Math.abs(a - b) <= eps, msg + " (atteso " + b + ", ottenuto " + a + ")");
}

// Angolo dell'indicatore: e' l'unica cosa che l'utente vede come "posizione".
function angleOf(k) {
  const m = /rotate\(([-0-9.]+) /.exec(k.dial.children.find(c => c.attrs["class"] === "ptr").attrs.transform);
  return m ? +m[1] : NaN;
}
const arcOf = k => k.dial.children.find(c => c.attrs["class"] === "arc").attrs.d;

// 1. Lineare: minimo a -135 gradi, centro a 0, massimo a +135.
{
  const k = makeKnob({ min: -12, max: 12, step: 0.5, value: 0, bipolar: true });
  near(angleOf(k), 0, 0.01, "lineare: valore 0 sta in cima");
  k.input.value = -12;
  near(angleOf(k), -135, 0.01, "lineare: minimo a -135 (scrittura esterna ridisegna)");
  k.input.value = 12;
  near(angleOf(k), 135, 0.01, "lineare: massimo a +135");
  check(k.output.textContent === "12.0", "output formattato, ottenuto " + k.output.textContent);
}

// 1b. Il track deve coprire 270 gradi con il vuoto in basso. Il cerchio SVG
//     comincia alle 3, quindi la rotazione e' l'unica cosa che decide dove
//     finisce il buco: sbagliarla mette il vuoto sotto l'indicatore.
{
  const k = makeKnob({ min: 0, max: 1, step: 0.01, value: 0.5 });
  const track = k.dial.children.find(c => c.attrs["class"] === "track");
  check(track.attrs.transform === "rotate(135 50 50)",
        "track: buco in basso, ottenuto " + track.attrs.transform);
  const dash = track.attrs["stroke-dasharray"].split(" ").map(Number);
  near(dash[0], 2 * Math.PI * 45 * 0.75, 0.05, "track: 3/4 di circonferenza visibile");
  near(dash[1], 2 * Math.PI * 45, 0.05, "track: il resto e' vuoto");
}

// 2. Bipolare: l'arco parte dal centro, non dal minimo.
{
  const k = makeKnob({ min: -24, max: 24, step: 0.5, value: 0, bipolar: true });
  check(arcOf(k) === "", "bipolare a zero: nessun arco");
  k.input.value = 12;
  const d = arcOf(k);
  check(d.startsWith("M 50.00 5.00"), "bipolare: l'arco parte dal centro in alto, ottenuto " + d.slice(0, 18));
}

// 3. Taper logaritmico: il 50% della corsa NON e' il 50% del valore.
{
  const lin = makeKnob({ min: 20, max: 1200, step: 5, value: 20 });
  const log = makeKnob({ min: 20, max: 1200, step: 5, value: 20, taper: "log" });
  lin.input.value = 610;
  log.input.value = 610;
  const tLin = (angleOf(lin) + 135) / 270;
  const tLog = (angleOf(log) + 135) / 270;
  near(tLin, 0.5, 0.01, "lineare: 610 ms sta a meta' corsa");
  // 610/20 = 30.5; log(30.5)/log(60) = 0.834
  near(tLog, 0.834, 0.01, "log: 610 ms sta all'83% della corsa");
  check(tLog > tLin, "log: i valori bassi occupano piu' corsa");
}

// 4. Snap sullo step: nessun valore inventato fra due tacche.
{
  const k = makeKnob({ min: 0, max: 1, step: 0.05, value: 0 });
  k.set(0.333);
  near(+k.input.value, 0.35, 1e-9, "0.333 si aggancia a 0.35");
  k.set(1.7);
  near(+k.input.value, 1, 1e-9, "oltre il massimo si ferma al massimo");
  k.set(-3);
  near(+k.input.value, 0, 1e-9, "sotto il minimo si ferma al minimo");
}

// 5. Valori decimali senza code binarie (0.1+0.2 non deve uscire dal DOM).
{
  const k = makeKnob({ min: 0, max: 1, step: 0.1, value: 0 });
  k.set(0.7);
  check(String(k.input.value) === "0.7", "0.7 resta 0.7, ottenuto " + k.input.value);
}

// 6. Contratto con il resto della pagina: il ciclo di sync scrive value e si
//    aspetta che il disegno segua, senza chiamare draw() a mano.
{
  const k = makeKnob({ min: 0, max: 24, step: 0.5, value: 6 });
  k.input.value = 18;                       // come fa render() col boost
  near(angleOf(k), 67.5, 0.01, "scrittura dall'esterno: 18/24 = 67.5 gradi");
  check(k.output.textContent === "18.0", "scrittura dall'esterno aggiorna il numero");
}

// 7. Callback assegnate dopo la costruzione (k.onInput = ...), che e' il modo
//    in cui la pagina le usa. Il percorso e' quello di un evento vero, non
//    k.set(): set() viene dal sync dello stato e non deve rimbalzare al motore.
{
  const k = makeKnob({ min: 0, max: 1, step: 0.01, value: 0 });
  let seen = null;
  k.onInput = v => { seen = v; };
  k.input._value = "0.42";                  // come fa il range nativo
  k.input.dispatch("input");
  near(seen, 0.42, 1e-9, "onInput assegnato dopo la costruzione");
}

// 8. Tastiera: il valore lo cambia il browser, l'evento input deve ridisegnare.
{
  const k = makeKnob({ min: 0, max: 1, step: 0.01, value: 0 });
  k.input._value = "0.8";                   // come fa il range nativo con ArrowUp
  k.input.dispatch("input");
  near(angleOf(k), 81, 0.5, "evento input nativo: la manopola segue");
}

// 9. Trascinamento: 200 px di corsa = tutta la scala, verso l'alto. E' la
//    mappa che l'utente sente sotto le dita, quindi va misurata.
{
  const k = makeKnob({ min: 0, max: 100, step: 1, value: 0 });
  let committed = null;
  k.onCommit = v => { committed = v; };
  k.dial.dispatch("pointerdown", { clientY: 200 });
  k.dial.dispatch("pointermove", { clientY: 100 });
  near(+k.input.value, 50, 1e-9, "trascinamento di 100 px su 200 = meta' corsa");
  k.dial.dispatch("pointerup", {});
  near(committed, 50, 1e-9, "il rilascio manda il valore al motore");
  k.dial.dispatch("pointerdown", { clientY: 100 });
  k.dial.dispatch("pointermove", { clientY: 100 - 200 * 5, shiftKey: true });
  check(+k.input.value === 100, "con Shift la corsa e' piu' fine ma arriva in fondo");
}

// 9b. La rotella non deve cambiare il valore. Il listener non esiste proprio:
//     e' la garanzia che sull'evento non ci sia un preventDefault che ruba lo
//     scroll alla pedaliera (web/scroll.js).
{
  const k = makeKnob({ min: 0, max: 1, step: 0.01, value: 0.5 });
  check(!k.dial.listeners.wheel, "la manopola non ascolta la rotella");
  const before = k.input.value;
  k.dial.dispatch("wheel", { deltaY: 120 });
  check(k.input.value === before, "un evento wheel non cambia il valore");
}

// 10. Struttura dell'integrazione: tre siti con la manopola e un'eccezione
//     voluta. L'EQ resta a slider verticali perche' un EQ si legge come una
//     curva: cinque cursori allineati si confrontano a colpo d'occhio, cinque
//     manopole no. Ci sta anche il volume, sulla stessa riga: e' un livello, e
//     una riga in meno si sente in altezza. Se qualcuno "uniforma" l'EQ a
//     manopole, questo test lo segnala invece di lasciarlo passare.
{
  const html = fs.readFileSync(path.join(__dirname, "..", "web", "index.html"), "utf8");
  const knobs = (html.match(/heldKnob\(/g) || []).length;
  check(knobs === 4, "index.html: una definizione + tre siti d'uso, trovati " + knobs);
  const sliders = (html.match(/type:"range"/g) || []).length;
  check(sliders === 1, "index.html: un solo slider nativo, quello dell'EQ; trovati " + sliders);
  check(/\.eq-band \.eq-slider input/.test(html), "index.html: l'EQ ha i suoi slider verticali");
  check(/eq-band vol/.test(html) || /extraClass:"vol"/.test(html),
        "index.html: il volume sta nella fila dell'EQ, staccato");
  check(!/eqVolKnob/.test(html), "index.html: il volume non e' piu' una manopola");
  check(/eq-band\.input/.test(html) || /extraClass:"input"/.test(html),
        "index.html: l'input trim sta nella fila dell'EQ, a sinistra e staccato");
  check(/label:"input"/.test(html), "index.html: lo slider e' contrassegnato input");
  check(/className:"unit boost"/.test(html) && /\.unit\.boost/.test(html),
        "index.html: il box Boost si restringe attorno all'unico controllo");
  check(/<script src="knob.js">/.test(html), "index.html carica knob.js");
  check(/<script src="scroll.js">/.test(html), "index.html carica scroll.js");
  check(/nzWheelToHorizontal\(board\)/.test(html), "index.html collega la rotella alla pedaliera");
}

if (fail) {
  console.error("knob: " + fail + " controlli falliti");
  process.exit(1);
}
console.log("knob: angoli, taper, snap e contratto con il sync verificati");
