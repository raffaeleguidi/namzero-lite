// Prova di web/scroll.js: la rotella verticale scorre la pedaliera, e nei casi
// in cui non deve intervenire lascia fare al browser.
//
// Non serve un DOM: la funzione lavora su qualunque oggetto con
// addEventListener/scrollLeft/clientWidth/scrollWidth. Gli eventi sono
// costruiti a mano, compreso `deltaMode` (0 = pixel, 1 = righe).
"use strict";

const fs = require("fs");
const path = require("path");
const vm = require("vm");

const src = fs.readFileSync(path.join(__dirname, "..", "web", "scroll.js"), "utf8");
const sandbox = { window: {}, Math };
vm.createContext(sandbox);
vm.runInContext(src, sandbox);
const install = sandbox.window.nzWheelToHorizontal;

let fail = 0;
function check(cond, msg) {
  if (!cond) { console.error("FAIL: " + msg); fail++; }
}

// Elemento finto: registra i listener e lo stato di scroll.
function fakeBox({ width = 300, content = 1200 } = {}) {
  const listeners = {};
  return {
    scrollLeft: 0,
    clientWidth: width,
    scrollWidth: content,
    listeners,
    addEventListener(type, fn) { (listeners[type] || (listeners[type] = [])).push(fn); },
    removeEventListener(type, fn) {
      const l = listeners[type] || [];
      const i = l.indexOf(fn);
      if (i >= 0) l.splice(i, 1);
    },
  };
}

function fire(box, props) {
  let prevented = false;
  const e = Object.assign({
    deltaMode: 0, deltaX: 0, deltaY: 0,
    ctrlKey: false, metaKey: false, altKey: false, shiftKey: false,
    defaultPrevented: false,
    preventDefault() { prevented = true; },
  }, props || {});
  (box.listeners.wheel || []).forEach(fn => fn(e));
  return prevented;
}

// 1. Caso base: deltaY diventa scrollLeft, e l'evento viene fermato (altrimenti
//    la pagina scorrerebbe anche in verticale sopra la pedaliera).
{
  const box = fakeBox();
  install(box);
  const prevented = fire(box, { deltaY: 120 });
  check(prevented, "deltaY: preventDefault chiamato");
  check(box.scrollLeft === 120, "deltaY: scrollLeft = 120, ottenuto " + box.scrollLeft);
  fire(box, { deltaY: -40 });
  check(box.scrollLeft === 80, "rotella inversa: scrollLeft = 80, ottenuto " + box.scrollLeft);
}

// 2. deltaMode 1 = righe: senza normalizzare, 3 "righe" sarebbero 3 pixel e la
//    pedaliera sembrerebbe bloccata (Firefox).
{
  const box = fakeBox();
  install(box);
  fire(box, { deltaY: 3, deltaMode: 1 });
  check(box.scrollLeft === 48, "deltaMode righe: 3 righe = 48 px, ottenuto " + box.scrollLeft);
}

// 3. Trackpad orizzontale: deltaX prevale, il browser sa cosa fare.
{
  const box = fakeBox();
  install(box);
  const prevented = fire(box, { deltaX: 60, deltaY: 4 });
  check(!prevented, "trackpad orizzontale: nessun preventDefault");
  check(box.scrollLeft === 0, "trackpad orizzontale: scrollLeft invariato");
}

// 4. Modificatori: zoom e gesti di sistema non sono nostri.
{
  for (const key of ["ctrlKey", "metaKey", "altKey", "shiftKey"]) {
    const box = fakeBox();
    install(box);
    const props = { deltaY: 120 };
    props[key] = true;
    const prevented = fire(box, props);
    check(!prevented && box.scrollLeft === 0, key + ": lasciato al browser");
  }
}

// 5. Contenuto che ci sta tutto: la rotella deve scorrere la pagina, non essere
//    mangiata dalla pedaliera.
{
  const box = fakeBox({ width: 1200, content: 1200 });
  install(box);
  const prevented = fire(box, { deltaY: 120 });
  check(!prevented, "tutto visibile: nessun preventDefault");
  check(box.scrollLeft === 0, "tutto visibile: nessuno scroll interno");
}

// 6. La funzione restituisce un modo per staccare il listener (evita doppioni
//    se una pagina viene riconfigurata).
{
  const box = fakeBox();
  const off = install(box);
  check((box.listeners.wheel || []).length === 1, "listener installato");
  off();
  check((box.listeners.wheel || []).length === 0, "listener staccato");
  fire(box, { deltaY: 120 });
  check(box.scrollLeft === 0, "dopo off() la rotella non e' piu' intercettata");
}

// 7. Un elemento assente non deve rompere l'avvio della pagina.
{
  const off = install(null);
  check(typeof off === "function", "install(null) restituisce una funzione");
}

if (fail) {
  console.error("scroll: " + fail + " controlli falliti");
  process.exit(1);
}
console.log("scroll: rotella -> orizzontale, con le eccezioni giuste");
