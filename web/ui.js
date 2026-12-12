// Rotellone condiviso: lo mostra durante ogni navigazione tra pagine.
(function () {
  var CSS = "#spinner{position:fixed;inset:0;background:rgba(8,10,14,.6);display:flex;align-items:center;justify-content:center;z-index:99;backdrop-filter:blur(2px)}#spinner.hidden{display:none}#spinner .ring{width:64px;height:64px;border:5px solid rgba(255,255,255,.15);border-top-color:#4fd1c5;border-radius:50%;animation:nzspin .8s linear infinite}@keyframes nzspin{to{transform:rotate(360deg)}}";
  if (!document.getElementById("spinner")) {
    var st = document.createElement("style"); st.textContent = CSS; document.head.appendChild(st);
    var d = document.createElement("div"); d.id = "spinner"; d.className = "hidden";
    var r = document.createElement("div"); r.className = "ring"; d.appendChild(r);
    document.body.appendChild(d);
  }
  var timer = null;
  window.nzShowSpinner = function () {
    var e = document.getElementById("spinner"); if (!e) return;
    e.classList.remove("hidden");
    // Rete di sicurezza: se la navigazione non avviene (link rotto, download
    // annullato, popup bloccato) il documento nuovo non carica mai e nessuno
    // toglierebbe piu' la rotella. Scade da sola.
    clearTimeout(timer);
    timer = setTimeout(function () {
      var x = document.getElementById("spinner"); if (x) x.classList.add("hidden");
    }, 8000);
  };
  window.nzHideSpinner = function () {
    var e = document.getElementById("spinner"); if (!e) return;
    e.classList.add("hidden");
    clearTimeout(timer);
  };

  // Un <a href> non e' sempre una navigazione. Non lo sono:
  //   - i download (<a download>): "Esporta" e' un <a download>, e mostrava la
  //     rotella perche' il click veniva preso per un cambio pagina. Non
  //     caricando un documento nuovo, nessuno la toglieva: restava a schermo
  //     finche' un altro evento la nascondeva, o per sempre;
  //   - i link che restano nella pagina ("#", "javascript:"), i target
  //     espliciti (_blank) e quelli marcati data-nospinner;
  //   - i percorsi che finiscono con un'estensione di file (una risorsa, non
  //     una pagina).
  function navigaDavvero(a) {
    if (!a) return false;
    if (typeof a.hasAttribute === "function") {
      if (a.hasAttribute("download") || a.hasAttribute("data-nospinner")) return false;
      if (a.getAttribute("target")) return false;
      var href = a.getAttribute("href") || "";
      if (!href || href.charAt(0) === "#") return false;
      if (/^javascript:/i.test(href)) return false;
      var path = href.split("#")[0].split("?")[0];
      if (/\.(json|nam|wav|zip|txt|log|pdf)$/i.test(path)) return false;
      return true;
    }
    // Elemento senza API DOM (non dovrebbe succedere nel browser).
    return false;
  }
  window.nzNavigaDavvero = navigaDavvero;

  document.addEventListener("DOMContentLoaded", function () {
    var links = document.querySelectorAll("a[href]");
    for (var i = 0; i < links.length; i++) {
      (function (a) {
        a.addEventListener("click", function (ev) {
          // Con un modificatore premuto il browser apre una scheda o una
          // finestra e questa pagina resta: la rotella coprirebbe una pagina
          // che non sta navigando.
          if (ev && (ev.metaKey || ev.ctrlKey || ev.shiftKey || ev.button === 1)) return;
          if (navigaDavvero(a)) window.nzShowSpinner();
        });
      })(links[i]);
    }
  });

  // Al ritorno con il tasto Indietro la pagina arriva dalla cache e
  // DOMContentLoaded non riscatta: senza questo la rotella del documento
  // precedente resterebbe sopra una pagina gia' pronta.
  window.addEventListener("pageshow", function () { window.nzHideSpinner(); });
})();

// Versione nel titolo della pagina.
//
// Presa da /api/ping e non scritta nell'HTML: cosi' il numero e' quello della
// build che sta rispondendo. Serve a distinguere a colpo d'occhio una copia di
// sviluppo da quella installata, che per il resto sono identiche - lo stesso
// motivo per cui il launcher la mette nel titolo della finestra.
//
// Il titolo originale viene conservato e la versione aggiunta in coda: se il
// ping non risponde (server vecchio senza il campo) il titolo resta quello di
// prima invece di mostrare un numero inventato.
(function () {
  var base = document.title;
  fetch("/api/ping", {cache: "no-store"})
    .then(function (r) { return r.json(); })
    .then(function (j) {
      if (j && j.version) document.title = base + " v" + j.version;
    })
    .catch(function () {});
})();
