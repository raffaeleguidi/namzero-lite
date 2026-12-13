// Metadati condivisi dalle viste "sintetiche" (stomp.html, preset.html).
//
// Perche' un file a parte: le stesse informazioni vivono in index.html (dentro
// SLOTS) e servono qui. Duplicarle in due pagine e' il modo piu' rapido per
// farle divergere: si cambia un colore nella pedaliera e la vista stomp resta
// indietro. `test/web_types_coherence_test.py` confronta questa tabella con
// quella di index.html (id, nome, colore) e fallisce se non coincidono.
//
// L'ordine e' quello della catena. Non e' decorativo: e' come il segnale
// attraversa i pedali, ed e' l'ordine che un chitarrista si aspetta di vedere.
"use strict";

// Colore di un pedale, preso dalla pedaliera. `id` e' la chiave dello stato
// (`st.slots.<id>.on`), tranne boost che ha `st.boost` e non e' uno slot.
const NZ_STOMP_BLOCKS = [
  {id: "comp", name: "Comp", color: "#a3c9a8"},
  // Il filter si accende SOLO con l'auto-engage dell'espressione (o un
  // trigger MIDI assegnato): `readonly` dice alla vista stomp di mostrarlo
  // senza renderlo cliccabile. Un tap qui non farebbe niente di utile: il
  // motore riporta `filter.on` ma lo comanda il pedale, non la UI.
  {id: "filter", name: "Filter", color: "#e6c39a", readonly: true},
  {id: "drive", name: "Drive", color: "#e8b39b"},
  {id: "mod", name: "Mod", color: "#c5b3e6"},
  {id: "delay", name: "Delay", color: "#a9c7e8"},
  {id: "reverb", name: "Reverb", color: "#d8b8d8"},
  // Il boost non sta nella fila dei pedali (e' nel rack "Opzioni generali") e
  // non ha un colore proprio: si usa il giallo di --on, quello che la
  // pedaliera usa gia' per dire "acceso".
  {id: "boost", name: "Boost", color: "#f6c453"},
];

// ── colore "spento" ────────────────────────────────────────────────────────
// Un blocco spento non e' grigio: e' lo STESSO colore, molto desaturato e
// piu' scuro, cosi' si riconosce il pedale anche da spento senza che l'occhio
// lo legga come "acceso". Si calcola qui e non con `filter: saturate()` in CSS
// perche' il filtro CSS avrebbe spento anche il testo e il bordo.

function nzHexToRgb(hex) {
  const h = String(hex).replace("#", "").trim();
  if (h.length === 3) {
    return [parseInt(h[0] + h[0], 16), parseInt(h[1] + h[1], 16), parseInt(h[2] + h[2], 16)];
  }
  return [parseInt(h.slice(0, 2), 16), parseInt(h.slice(2, 4), 16), parseInt(h.slice(4, 6), 16)];
}

function nzRgbToHsl([r, g, b]) {
  r /= 255; g /= 255; b /= 255;
  const max = Math.max(r, g, b), min = Math.min(r, g, b);
  const l = (max + min) / 2;
  if (max === min) return [0, 0, l];
  const d = max - min;
  const s = l > 0.5 ? d / (2 - max - min) : d / (max + min);
  let h;
  if (max === r) h = ((g - b) / d + (g < b ? 6 : 0));
  else if (max === g) h = (b - r) / d + 2;
  else h = (r - g) / d + 4;
  return [h * 60, s, l];
}

function nzHslToHex(h, s, l) {
  const c = (1 - Math.abs(2 * l - 1)) * s;
  const hp = (h % 360) / 60;
  const x = c * (1 - Math.abs((hp % 2) - 1));
  let rgb;
  if (hp < 1) rgb = [c, x, 0];
  else if (hp < 2) rgb = [x, c, 0];
  else if (hp < 3) rgb = [0, c, x];
  else if (hp < 4) rgb = [0, x, c];
  else if (hp < 5) rgb = [x, 0, c];
  else rgb = [c, 0, x];
  const m = l - c / 2;
  const to = (v) => {
    const n = Math.round((v + m) * 255);
    return Math.max(0, Math.min(255, n)).toString(16).padStart(2, "0");
  };
  return "#" + to(rgb[0]) + to(rgb[1]) + to(rgb[2]);
}

// Quanto spegnere. Tre vincoli, misurati sugli screenshot veri:
//   - troppo poco e un blocco spento sembra acceso (con L 0.235 il filter
//     spento aveva ancora un corpo marrone ben visibile);
//   - troppo e le tinte collassano fra loro: il colore serve a riconoscere il
//     pedale anche da spento, quindi deve restare (0.22 di saturazione tiene
//     la tinta, la luminanza bassa non lascia spazio a errori di arrotondamento
//     a 8 bit: i sette spenti restano tutti diversi);
//   - il testo deve restare leggibile: a L 0.15 il contrasto del testo spento
//     e' ~8:1.
const NZ_DIM_SATURATION = 0.22;
const NZ_DIM_LIGHTNESS = 0.15;

function nzDim(hex) {
  const [h, , ] = nzRgbToHsl(nzHexToRgb(hex));
  return nzHslToHex(h, NZ_DIM_SATURATION, NZ_DIM_LIGHTNESS);
}

// ── variante attiva di un blocco ───────────────────────────────────────────
// Sotto il nome va scritta la variante scelta (klon, chorus, ping-pong...), non
// "acceso/spento": lo stato si legge gia' dal colore, la variante no. Chi non
// ne ha una (comp, reverb, boost) resta senza seconda riga.
//
// Il filter non ha varianti selezionabili: e' sempre il wah, e il blocco si
// chiama gia' "Filter". Non si scrive niente.
const NZ_VARIANTE = {
  drive: function (st) { return (st.slots && st.slots.drive && st.slots.drive.type) || ""; },
  mod: function (st) { return (st.slots && st.slots.mod && st.slots.mod.type) || ""; },
  delay: function (st) { return (st.slots && st.slots.delay && st.slots.delay.mode) || ""; },
};

// "ping_pong" -> "ping-pong": il trattino basso e' il nome nel file, non come
// si scrive.
function nzVariante(st, id) {
  const f = NZ_VARIANTE[id];
  if (!f) return "";
  // Stato assente (motore appena partito, o chiamata da un test): stringa
  // vuota, non un'eccezione che fermerebbe l'aggiornamento di tutti i blocchi.
  if (!st || !st.slots) return "";
  const v = String(f(st) || "");
  return v.replace(/_/g, "-");
}

if (typeof module !== "undefined" && module.exports) {
  // Usato dai test Node: senza browser non c'e' window.
  module.exports = { NZ_STOMP_BLOCKS, NZ_VARIANTE, nzDim, nzVariante,
                     nzHexToRgb, nzRgbToHsl, nzHslToHex };
}
