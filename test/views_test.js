// Prova di web/views.js: colori spenti e metadati dei blocchi.
//
// Perche' esiste: il colore "spento" e' calcolato (stessa tinta, molto
// desaturata). Se la formula sbaglia, un pedale spento puo' sembrare acceso o
// perdere del tutto il colore, e la vista stomp smette di servire al suo scopo -
// riconoscere a colpo d'occhio cosa e' acceso. E' una funzione pura: si prova
// senza browser.
"use strict";

const path = require("path");
const v = require(path.join(__dirname, "..", "web", "views.js"));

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

function hsl(hex) {
  return v.nzRgbToHsl(v.nzHexToRgb(hex));
}

// ── conversioni ────────────────────────────────────────────────────────────
{
  console.log("conversioni");
  const rgb = v.nzHexToRgb("#a3c9a8");
  check("hex -> rgb", rgb.join(",") === "163,201,168", rgb);
  const corto = v.nzHexToRgb("#abc");
  check("hex corto -> rgb", corto.join(",") === "170,187,204", corto);
  // Round-trip su un colore noto: se la conversione perdesse la tinta, il
  // colore spento sarebbe di un altro pedale.
  const round = v.nzHslToHex(...hsl("#a3c9a8"));
  check("hsl -> hex ricostruisce il colore", round === "#a3c9a8", round);
}

// ── spento: stessa tinta, piu' scuro, desaturato ───────────────────────────
{
  console.log("\ncolore spento");
  for (const b of v.NZ_STOMP_BLOCKS) {
    const [h0, s0, l0] = hsl(b.color);
    const spento = v.nzDim(b.color);
    const [h1, s1, l1] = hsl(spento);
    // La tinta deve restare: e' quello che permette di riconoscere il pedale.
    // 4 gradi di tolleranza coprono l'arrotondamento a 8 bit.
    let dh = Math.abs(h1 - h0);
    if (dh > 180) dh = 360 - dh;
    check(b.id + ": tinta conservata", dh < 4, { acceso: h0, spento: h1 });
    check(b.id + ": piu' scuro", l1 < l0 - 0.3, { acceso: l0, spento: l1 });
    // La saturazione si controlla in assoluto, non rispetto all'acceso: i
    // colori di partenza hanno saturazioni molto diverse (da 0.26 a 0.66) e un
    // rapporto fisso renderebbe o troppo spento il comp o troppo acceso il
    // boost. Il vincolo vero e' "spento resta spento", cioe' sotto 0.35.
    check(b.id + ": saturazione da spento sotto 0.35", s1 <= 0.35, { acceso: s0, spento: s1 });
    // Leggibilita': il fondo spento deve essere scuro abbastanza da reggere il
    // testo chiaro usato dalla pagina (#b9c0cf).
    check(b.id + ": fondo abbastanza scuro per il testo chiaro", l1 <= 0.28, l1);
  }
}

// ── due pedali diversi non collassano sullo stesso colore spento ───────────
{
  console.log("\ni colori spenti restano distinguibili");
  const visti = new Map();
  let collisioni = 0;
  for (const b of v.NZ_STOMP_BLOCKS) {
    const s = v.nzDim(b.color);
    if (visti.has(s)) collisioni++;
    visti.set(s, b.id);
  }
  check("nessun colore spento duplicato", collisioni === 0,
        [...visti.entries()].map(([k, id]) => k + ":" + id));
}

// ── variante attiva ────────────────────────────────────────────────────────
{
  console.log("\nvariante mostrata sotto il nome");
  const st = {slots: {
    drive: {type: "tubescreamer"},
    mod: {type: "univibe"},
    delay: {mode: "ping_pong_stereo"},
    filter: {on: true},
  }};
  check("drive: il tipo", v.nzVariante(st, "drive") === "tubescreamer");
  check("mod: il tipo", v.nzVariante(st, "mod") === "univibe");
  // Il trattino basso e' nel nome del file, non si scrive.
  check("delay: il modo con il trattino", v.nzVariante(st, "delay") === "ping-pong-stereo",
        v.nzVariante(st, "delay"));
  check("filter: niente variante", v.nzVariante(st, "filter") === "");
  check("comp: niente variante", v.nzVariante(st, "comp") === "");
  check("boost: niente variante", v.nzVariante(st, "boost") === "");
  // Stato incompleto (motore appena partito): stringa vuota, non "undefined".
  check("stato senza slot: vuoto", v.nzVariante({}, "drive") === "",
        v.nzVariante({}, "drive"));
  check("stato nullo: vuoto", v.nzVariante(null, "drive") === "",
        v.nzVariante(null, "drive"));
}

// ── metadati ───────────────────────────────────────────────────────────────
{
  console.log("\nmetadati dei blocchi");
  const id = v.NZ_STOMP_BLOCKS.map((b) => b.id);
  check("ordine di catena: comp, filter, drive, mod, delay, reverb, boost",
        id.join(",") === "comp,filter,drive,mod,delay,reverb,boost", id);
  check("il filter e' di sola lettura",
        v.NZ_STOMP_BLOCKS.find((b) => b.id === "filter").readonly === true);
  // Il filter si accende solo con l'auto-engage: se un giorno qualcuno toglie
  // il flag, la vista stomp lo renderebbe cliccabile e il tap non farebbe
  // niente (il motore ignora `on` sul filter da li').
  const altri = v.NZ_STOMP_BLOCKS.filter((b) => b.id !== "filter");
  check("gli altri blocchi sono cliccabili", altri.every((b) => !b.readonly),
        altri.filter((b) => b.readonly).map((b) => b.id));
  check("ogni blocco ha un colore valido",
        v.NZ_STOMP_BLOCKS.every((b) => /^#[0-9a-f]{6}$/i.test(b.color)));
}

if (falliti) {
  console.log("\n" + falliti + " controlli falliti");
  process.exit(1);
}
console.log("\n" + verifiche + " controlli, tutti passano");
process.exit(0);
