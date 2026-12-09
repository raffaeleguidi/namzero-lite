/* scroll.js — la rotella verticale scorre in orizzontale la pedaliera.
 *
 * Perche' esiste: `main` e' una fila di pedali con overflow-x. Con un mouse
 * normale la rotella manda solo deltaY, quindi su uno schermo stretto i pedali
 * fuori vista sarebbero irraggiungibili senza trascinare la barra in fondo.
 * Qui deltaY diventa scrollLeft: la rotella fa quello che ci si aspetta.
 *
 * Non tocca il comportamento dei potenziometri: da quando web/knob.js non
 * ascolta piu' la rotella, l'evento arriva qui e regola lo scorrimento invece
 * del valore. E' la separazione voluta: rotella = muoversi, trascinamento =
 * regolare.
 *
 * Casi lasciati al browser:
 *   - deltaX prevalente (trackpad orizzontale): e' gia' uno scroll laterale;
 *   - Shift+rotella: i browser la convertono gia' in orizzontale;
 *   - Ctrl/Cmd/Alt: zoom o gesti di sistema, non nostri;
 *   - contenuto che ci sta tutto (scrollWidth <= clientWidth): la pagina
 *     scorre come sempre, la rotella non viene mangiata.
 */
(function (global) {
  "use strict";

  var LINE_PX = 16;   // deltaMode 1 = righe, non pixel (Firefox)

  function wheelToHorizontal(el, opts) {
    if (!el) return function () {};
    var o = opts || {};

    function onWheel(e) {
      if (e.defaultPrevented) return;
      if (e.ctrlKey || e.metaKey || e.altKey || e.shiftKey) return;
      if (Math.abs(e.deltaX) > Math.abs(e.deltaY)) return;
      if (el.scrollWidth <= el.clientWidth + 1) return;

      var d = e.deltaY;
      if (e.deltaMode === 1) d *= LINE_PX;
      else if (e.deltaMode === 2) d *= el.clientWidth;
      if (!d) return;

      e.preventDefault();
      el.scrollLeft += d;
      if (typeof o.onScroll === "function") o.onScroll(el.scrollLeft);
    }

    el.addEventListener("wheel", onWheel, { passive: false });
    return function off() { el.removeEventListener("wheel", onWheel); };
  }

  global.nzWheelToHorizontal = wheelToHorizontal;
})(typeof window !== "undefined" ? window : globalThis);
