#!/usr/bin/env python3
"""Le liste dei tipi devono coincidere fra motore, UI e server.

Perche' esiste: lo stesso elenco vive in tre posti e nessuno li lega.

  src/control/mod_types.h    kModTypeNames            (motore)
  web/index.html             types:[...] dello slot   (menu a tendina)
  web/server.py              _MIDI_SELECT_KEYS        (validazione MIDI)

Aggiungere un tipo in uno solo dei tre produce un guasto silenzioso: il menu
non lo mostra (l'utente non sa che esiste), oppure il motore accetta un tipo
che la UI non sa mandare, oppure il salvataggio della mappa MIDI rifiuta la
chiave con un errore che non c'entra nulla con quello che si sta facendo.
E' successo davvero con il chorus: aggiunto al motore e alla UI, ma la
validazione lato server sarebbe rimasta indietro se non ci si fosse pensato.

Il test non importa ne' compila il motore: legge i file. Sono tutte tabelle
di stringhe, e leggerle e' meno fragile che esporle.
"""
import os
import re
import sys

QUI = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(QUI)

falliti = []
verifiche = 0


def check(nome, condizione, dettaglio=""):
    global verifiche
    verifiche += 1
    if condizione:
        print("  ok   %s" % nome)
    else:
        print("  FAIL %s %s" % (nome, dettaglio))
        falliti.append(nome)


def leggi(percorso):
    with open(os.path.join(REPO, percorso), encoding="utf-8") as f:
        return f.read()


def tabella_c(testo, nome):
    """Estrae gli elementi di `constexpr const char* NOME[] = {...};`."""
    m = re.search(r"\b%s\[\]\s*=\s*\{(.*?)\}" % re.escape(nome), testo, re.S)
    if not m:
        return None
    return re.findall(r'"([^"]*)"', m.group(1))


def tabella_js(testo, slot_id, chiave):
    """`{id:"mod", ..., types:["a","b"]}` -> ['a','b'].

    Si cerca la voce dello slot in SLOTS, non il primo `types` del file: lo
    stesso nome di campo si ripete per piu' slot.
    """
    m = re.search(r'\{id:"%s",.*?\b%s:\[(.*?)\]' % (re.escape(slot_id), chiave),
                  testo, re.S)
    if not m:
        return None
    return re.findall(r'"([^"]*)"', m.group(1))


def chiavi_select_server(testo):
    m = re.search(r"_MIDI_SELECT_KEYS\s*=\s*\((.*?)\)\s*\n", testo, re.S)
    if not m:
        return None
    return re.findall(r'"([^"]*)"', m.group(1))


def blocchi_vista(testo):
    """Voci di `NZ_STOMP_BLOCKS` in web/views.js: [(id, nome, colore)].

    La vista stomp ha la sua tabella perche' l'ordine e' quello della catena
    (con il boost in fondo), non quello dei pedali. Ma colori e nomi devono
    essere quelli della pedaliera: se cambia un colore in index.html senza
    toccare views.js, la stomp mostra un pedale di un altro colore.
    """
    m = re.search(r"NZ_STOMP_BLOCKS\s*=\s*\[(.*?)\]\s*;", testo, re.S)
    if not m:
        return None
    voci = []
    for riga in re.finditer(
            r'\{\s*id:\s*"([^"]+)"\s*,\s*name:\s*"([^"]+)"\s*,\s*color:\s*"([^"]+)"',
            m.group(1)):
        voci.append((riga.group(1), riga.group(2), riga.group(3)))
    return voci


def slots_pedaliera(testo):
    """{id: (nome, colore)} dagli oggetti di SLOTS in index.html."""
    m = re.search(r"const SLOTS\s*=\s*\[(.*?)\n\];", testo, re.S)
    if not m:
        return None
    out = {}
    for riga in re.finditer(
            r'\{id:\s*"([^"]+)"\s*,\s*name:\s*"([^"]+)"\s*,\s*color:\s*"([^"]+)"',
            m.group(1)):
        out[riga.group(1)] = (riga.group(2), riga.group(3))
    return out


def righe_settings(testo):
    m = re.search(r"const MIDI_SELECT_ROWS = \[(.*?)\];", testo, re.S)
    if not m:
        return None
    return re.findall(r'\["([^"]+)"', m.group(1))


def main():
    mod_h = leggi("src/control/mod_types.h")
    drive_h = leggi("src/control/drive_types.h")
    delay_h = leggi("src/control/delay_modes.h")
    index = leggi("web/index.html")
    server = leggi("web/server.py")
    settings = leggi("web/settings.html")

    gruppi = [
        ("mod", "kModTypeNames", "types", mod_h),
        ("drive", "kDriveTypeNames", "types", drive_h),
        ("delay", "kDelayModeNames", "modes", delay_h),
    ]

    server_keys = chiavi_select_server(server)
    settings_keys = righe_settings(settings)
    check("ho trovato _MIDI_SELECT_KEYS in server.py", server_keys is not None)
    check("ho trovato MIDI_SELECT_ROWS in settings.html", settings_keys is not None)

    for slot_id, costante, chiave_js, sorgente in gruppi:
        print("\n%s" % slot_id)
        motore = tabella_c(sorgente, costante)
        check("%s leggibile in C++" % costante, bool(motore), motore)

        ui = tabella_js(index, slot_id, chiave_js)
        check("index.html elenca lo slot %s" % slot_id, ui is not None)
        # L'ordine conta: la UI manda l'indice, il motore lo usa per i set di
        # parametri e per le tabelle G-Board storiche.
        check("index.html ha gli stessi tipi e lo stesso ordine del motore",
              ui == motore, "ui=%s motore=%s" % (ui, motore))

        if server_keys is not None:
            attese = ["%s.%s" % (slot_id, n) for n in (motore or [])]
            mancanti = [k for k in attese if k not in server_keys]
            check("server.py accetta tutte le chiavi %s.*" % slot_id,
                  not mancanti, "mancano: %s" % mancanti)

        if settings_keys is not None:
            attese = ["%s.%s" % (slot_id, n) for n in (motore or [])]
            mancanti = [k for k in attese if k not in settings_keys]
            check("settings.html ha una riga per ogni %s.*" % slot_id,
                  not mancanti, "mancano: %s" % mancanti)

    # ── vista stomp contro pedaliera: stessi nomi e stessi colori ─────────
    print("\nvista stomp vs pedaliera")
    views = leggi("web/views.js")
    blocchi = blocchi_vista(views)
    pedaliera = slots_pedaliera(index)
    check("ho trovato NZ_STOMP_BLOCKS in views.js", blocchi is not None, blocchi)
    check("ho trovato gli slot in index.html", pedaliera is not None)

    if blocchi is not None and pedaliera is not None:
        for bid, nome, colore in blocchi:
            if bid == "boost":
                continue  # il boost non e' uno slot: colore suo, non in SLOTS
            atteso = pedaliera.get(bid)
            check("stomp.%s esiste nella pedaliera" % bid, atteso is not None, atteso)
            if atteso is None:
                continue
            check("stomp.%s: stesso nome" % bid, atteso[0] == nome,
                  "stomp=%s pedaliera=%s" % (nome, atteso[0]))
            check("stomp.%s: stesso colore" % bid,
                  atteso[1].lower() == colore.lower(),
                  "stomp=%s pedaliera=%s" % (colore, atteso[1]))
        # Il filter deve restare in sola lettura: si accende con l'auto-engage.
        riga_filter = re.search(r'\{\s*id:\s*"filter".*?\}', views, re.S)
        check("stomp.filter e' di sola lettura",
              riga_filter is not None and "readonly: true" in riga_filter.group(0),
              riga_filter.group(0)[:120] if riga_filter else None)

    # Un tipo che il motore rimuove ma la UI continua a mostrare e' lo stesso
    # guasto al contrario: il menu propone qualcosa che il motore rifiuta.
    print("\nnessun tipo in piu' nella UI")
    for slot_id, costante, chiave_js, sorgente in gruppi:
        motore = tabella_c(sorgente, costante) or []
        ui = tabella_js(index, slot_id, chiave_js) or []
        extra = [k for k in ui if k not in motore]
        check("index.html non propone tipi assenti dal motore per %s" % slot_id,
              not extra, "in piu': %s" % extra)

    if falliti:
        print("\n%d controlli falliti: %s" % (len(falliti), ", ".join(falliti)))
        return 1
    print("\n%d controlli, tutti passano" % verifiche)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
