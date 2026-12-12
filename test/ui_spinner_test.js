// Prova del rotellone condiviso (web/ui.js) senza browser.
//
// Perche' esiste: ui.js mostra la rotella al click su OGNI <a href>, perche'
// presume che un link sia una navigazione. "Esporta" e' un <a download>: un
// click non cambia pagina, quindi nessun documento nuovo arrivava a togliere
// la rotella e restava a schermo ("a volte rimane la rotella e non scarica").
// Il difetto non si vede in un test della pagina: si vede solo guardando cosa
// succede al click, che e' quello che si fa qui.
"use strict";

const fs = require("fs");
const path = require("path");
const vm = require("vm");

const SORGENTE = path.join(__dirname, "..", "web", "ui.js");

// ── DOM minimo ─────────────────────────────────────────────────────────────
class ClassList {
  constructor(el) { this.el = el; this.set = new Set((el.className || "").split(/\s+/).filter(Boolean)); }
  add(c) { this.set.add(c); this._sync(); }
  remove(c) { this.set.delete(c); this._sync(); }
  contains(c) { return this.set.has(c); }
  _sync() { this.el.className = [...this.set].join(" "); }
}

class El {
  constructor(tag) {
    this.tagName = tag;
    this.className = "";
    this.attrs = {};
    this.children = [];
    this.listeners = {};
    this.textContent = "";
    this.classList = new ClassList(this);
  }
  setAttribute(k, v) { this.attrs[k] = String(v); }
  getAttribute(k) { return Object.prototype.hasOwnProperty.call(this.attrs, k) ? this.attrs[k] : null; }
  hasAttribute(k) { return this.getAttribute(k) !== null; }
  appendChild(c) { this.children.push(c); return c; }
  addEventListener(ev, fn) { (this.listeners[ev] || (this.listeners[ev] = [])).push(fn); }
  click(extra) {
    const e = Object.assign({ metaKey: false, ctrlKey: false, shiftKey: false, button: 0 }, extra || {});
    (this.listeners.click || []).forEach(fn => fn(e));
  }
}

function link(href, extra) {
  const a = new El("a");
  a.setAttribute("href", href);
  Object.entries(extra || {}).forEach(([k, v]) => a.setAttribute(k, v));
  return a;
}

let falliti = 0;
let verifiche = 0;
function check(nome, condizione, dettaglio) {
  verifiche++;
  if (condizione) {
    console.log("  ok   " + nome);
  } else {
    console.log("  FAIL " + nome + (dettaglio !== undefined ? " " + JSON.stringify(dettaglio) : ""));
    falliti++;
  }
}

function ambiente(links) {
  const spinner = new El("div");
  spinner.id = "spinner";
  // Attraverso classList, non con className: il set interno e' la verita'.
  spinner.classList.add("hidden");

  const documentListeners = {};
  const windowListeners = {};
  const document = {
    title: "namzero-lite",
    head: new El("head"),
    body: new El("body"),
    createElement(tag) { return new El(tag); },
    getElementById(id) { return id === "spinner" ? spinner : null; },
    querySelectorAll(sel) { return sel === "a[href]" ? links : []; },
    addEventListener(ev, fn) { (documentListeners[ev] || (documentListeners[ev] = [])).push(fn); },
  };
  const window = {
    addEventListener(ev, fn) { (windowListeners[ev] || (windowListeners[ev] = [])).push(fn); },
    setTimeout: (fn, ms) => setTimeout(fn, ms),
    clearTimeout,
  };
  // fetch della versione nel titolo: risposta vuota, qui non interessa.
  const fetch = () => Promise.resolve({ json: () => Promise.resolve({}) });

  const sandbox = {
    document, window, fetch, setTimeout, clearTimeout, console,
    RegExp, Date, Promise,
  };
  sandbox.window.document = document;
  vm.createContext(sandbox);
  vm.runInContext(fs.readFileSync(SORGENTE, "utf8"), sandbox, { filename: "ui.js" });
  (documentListeners.DOMContentLoaded || []).forEach(fn => fn());
  return { document, window, windowListeners, spinner, sandbox };
}

// ── casi ───────────────────────────────────────────────────────────────────
{
  console.log("un link di navigazione mostra la rotella");
  const nav = link("/settings.html");
  const { spinner } = ambiente([nav]);
  check("all'inizio e' nascosta", spinner.classList.contains("hidden"));
  nav.click();
  check("dopo il click e' visibile", !spinner.classList.contains("hidden"));
}

{
  console.log("\nun download NON mostra la rotella");
  const dl = link("/api/presets/download?name=plexi&t=1", { download: "plexi.json" });
  const { spinner } = ambiente([dl]);
  dl.click();
  check("la rotella resta nascosta", spinner.classList.contains("hidden"));
}

{
  console.log("\naltri casi che non navigano");
  const casi = [
    ["ancora nella pagina", link("#"), false],
    ["javascript:", link("javascript:void(0)"), false],
    ["target _blank", link("/settings.html", { target: "_blank" }), false],
    ["data-nospinner", link("/settings.html", { "data-nospinner": "" }), false],
    ["un percorso con estensione di file", link("/files/preset.json"), false],
    ["una pagina", link("/index.html"), true],
  ];
  for (const [nome, a, deveNavigare] of casi) {
    const { spinner } = ambiente([a]);
    a.click();
    const visibile = !spinner.classList.contains("hidden");
    check(nome + (deveNavigare ? " naviga" : " non naviga"), visibile === deveNavigare,
          { visibile, atteso: deveNavigare });
  }
}

{
  console.log("\ncon un modificatore non si copre la pagina");
  const nav = link("/settings.html");
  const { spinner } = ambiente([nav]);
  nav.click({ metaKey: true });
  check("Cmd+click lascia la rotella nascosta", spinner.classList.contains("hidden"));
  nav.click({ button: 1 });
  check("click centrale idem", spinner.classList.contains("hidden"));
}

{
  console.log("\npageshow la nasconde (ritorno dal tasto Indietro)");
  const nav = link("/settings.html");
  const { spinner, windowListeners } = ambiente([nav]);
  nav.click();
  check("visibile dopo il click", !spinner.classList.contains("hidden"));
  (windowListeners.pageshow || []).forEach(fn => fn());
  check("nascosta dopo pageshow", spinner.classList.contains("hidden"));
}

if (falliti) {
  console.log("\n" + falliti + " controlli falliti");
  process.exit(1);
}
console.log("\n" + verifiche + " controlli, tutti passano");
// I timer dello spinner (8 s) terrebbero vivo il processo: uscita esplicita.
process.exit(0);
