#!/usr/bin/env python3
"""Test della parte server della configurazione MIDI (senza motore).

Copre le due cose che si rompono in silenzio:
  1. la validazione: un CC fuori range o un canale a 17 devono essere rifiutati
     con un messaggio chiaro, non accettati e poi ignorati dal motore;
  2. il salvataggio: il patch della UI viene FUSO nel midi.json esistente, non
     lo sostituisce, e un backup del file precedente resta disponibile.

Non serve un motore in esecuzione: le funzioni si importano dal server e il
percorso della config e' puntato a una directory temporanea.

Uso:  python3 test/midi_api_test.py [-v]
"""
import importlib.util
import json
import os
import shutil
import sys
import tempfile

QUI = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(QUI)
SERVER = os.path.join(REPO, "web", "server.py")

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


def carica_server(root):
    """Importa web/server.py con la config puntata su `root`."""
    os.environ["NAMZERO_ROOT"] = root
    os.environ["NAMZERO_CTL_SOCKET"] = os.path.join(root, "nessun-motore.sock")
    spec = importlib.util.spec_from_file_location("nz_server", SERVER)
    modulo = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(modulo)
    return modulo


def main():
    root = tempfile.mkdtemp(prefix="namzero-midi-test-")
    try:
        os.makedirs(os.path.join(root, "config"))
        copia = os.path.join(root, "config", "midi.json")
        shutil.copy(os.path.join(REPO, "config", "midi.json"), copia)

        m = carica_server(root)

        print("validazione")
        # (dati, deve_passare, etichetta)
        casi = [
            ({"cc": {"drive": 20}}, True, "CC valido"),
            ({"cc": {"drive": -1}}, True, "CC -1 = disattivato"),
            ({"cc": {"drive": 128}}, False, "CC 128 fuori range"),
            ({"cc": {"drive": 200}}, False, "CC 200 fuori range"),
            ({"cc": {"drive": "20"}}, False, "CC come stringa"),
            ({"cc": {"drive": True}}, False, "CC booleano"),
            ({"boost": {"cc": 44, "db": 30}}, False, "boost.db fuori range"),
            ({"boost": {"cc": 44, "db": -24}}, True, "boost.db al minimo"),
            ({"gboard": {"pc_effects_channel": 16}}, True, "canale 16"),
            ({"gboard": {"pc_effects_channel": 17}}, False, "canale 17"),
            ({"gboard": {"pc_effects_channel": 0}}, False, "canale 0"),
            ({"gboard": {"preset_pc": "si"}}, False, "booleano come stringa"),
            ({"switches": "boh"}, False, "switches non valido"),
            ({"switches": "edge"}, True, "switches edge"),
            ({"devices": ["iCON G_Boar"]}, True, "nome con spazi (macOS)"),
            ({"devices": ["a\x01b"]}, False, "carattere di controllo"),
            ({"devices": "hw:XTONE"}, False, "devices non e' una lista"),
            ({"expression_ccs": []}, False, "expression_ccs vuoto"),
            ({"expression_ccs": [7, 4, 1]}, True, "expression_ccs valido"),
            ({"wah_threshold": 1.5}, False, "wah_threshold fuori range"),
            ({"enabled": "no"}, False, "enabled non booleano"),
            ({}, True, "patch vuoto"),
            # blocchi che prima la UI non mostrava
            ({"expression": {"min_raw": 0, "max_raw": 127, "ccs": [7, 4]}}, True,
             "expression valido"),
            ({"expression": {"min_raw": 0, "max_raw": 200}}, False,
             "expression.max_raw fuori range"),
            ({"expression": {"ccs": []}}, False, "expression.ccs vuoto"),
            ({"wah_autoengage": {"threshold": 0.1, "engage_ms": 100}}, True,
             "wah valido"),
            ({"wah_autoengage": {"threshold": 1.5}}, False, "wah.threshold fuori"),
            ({"wah_autoengage": {"engage_ms": 6000}}, False, "wah.engage_ms fuori"),
            ({"looper": {"toggle": 40, "stop": -1, "clear": -1}}, True, "looper valido"),
            ({"looper": {"toggle": 200}}, False, "looper.toggle fuori"),
            ({"ble": {"socket": "/tmp/x.sock"}}, True, "ble valido"),
            ({"ble": {"socket": ""}}, False, "ble.socket vuoto"),
            # triggers: il cuore della richiesta (pedaliera che manda PC)
            ({"triggers": {"delay": {"kind": "pc", "num": 11, "channel": 9}}}, True,
             "trigger PC canale 9"),
            ({"triggers": {"delay": {"kind": "cc", "num": 20, "channel": 1}}}, True,
             "trigger CC"),
            ({"triggers": {"filter": {"kind": "cc", "num": 43, "channel": 1}}}, True,
             "trigger filter (wah)"),
            ({"triggers": {"delay": {"kind": "sysex", "num": 1, "channel": 1}}}, False,
             "trigger kind non valido"),
            ({"triggers": {"delay": {"kind": "pc", "num": 200, "channel": 1}}}, False,
             "trigger num fuori range"),
            ({"triggers": {"delay": {"kind": "pc", "num": 11, "channel": 0}}}, False,
             "trigger canale 0"),
            ({"triggers": {"delay": {"kind": "pc", "num": 11, "channel": 17}}}, False,
             "trigger canale 17"),
            ({"triggers": {"volano": {"kind": "pc", "num": 1, "channel": 1}}}, False,
             "trigger azione sconosciuta"),
            ({"triggers": {"reverb": {"kind": "pc", "num": 0, "channel": 16}}}, True,
             "trigger ai limiti"),
            ({"triggers": {"delay": {"kind": "pc", "num": 11, "channel": 9, "led": 3}}},
             True, "trigger con LED"),
            ({"triggers": {"delay": {"kind": "pc", "num": 11, "channel": 9, "led": 9}}},
             False, "LED fuori range (0-7)"),
            # null = togli la mappatura (la UI manda cosi' una riga svuotata).
            ({"triggers": {"mod.phaser": None}}, True, "trigger null (togli)"),
            # Due righe sullo stesso PC e canale: una sola azione per messaggio.
            ({"triggers": {"mod.flanger": {"kind": "pc", "num": 2, "channel": 9},
                            "mod.phaser": {"kind": "pc", "num": 2, "channel": 9}}},
             False, "doppio PC fra selezioni"),
            # ...ma su canali diversi restano due comandi distinti.
            ({"triggers": {"mod.flanger": {"kind": "pc", "num": 2, "channel": 9},
                            "mod.phaser": {"kind": "pc", "num": 2, "channel": 1}}},
             True, "stesso PC su canali diversi"),
        ]
        for dati, deve_passare, etichetta in casi:
            try:
                m._validate_midi(dati)
                passato = True
                motivo = ""
            except ValueError as exc:
                passato = False
                motivo = str(exc)
            check("%-32s (%s)" % (etichetta, "accettato" if deve_passare else "rifiutato"),
                  passato == deve_passare,
                  "" if passato == deve_passare else "-> %s" % (motivo or "accettato"))

        print("\nsalvataggio")
        prima = m.midi_config()
        check("config iniziale letta", bool(prima.get("gboard")), str(prima)[:60])

        patch = m._validate_midi({"devices": ["iCON G_Boar"],
                                  "gboard": {"device": "iCON G_Boar"}})
        salvata = m._write_midi(patch)

        check("devices aggiornati", salvata["devices"] == ["iCON G_Boar"],
              str(salvata.get("devices")))
        check("gboard.device aggiornato", salvata["gboard"]["device"] == "iCON G_Boar",
              str(salvata["gboard"].get("device")))
        # Il punto del merge: le chiavi che la UI non manda devono restare.
        check("boost.cc non toccato", salvata["boost"]["cc"] == prima["boost"]["cc"])
        check("cc.drive non toccato", salvata["cc"]["drive"] == prima["cc"]["drive"])
        check("gboard.mod_cc non toccato",
              salvata["gboard"]["mod_cc"] == prima["gboard"]["mod_cc"])
        check("backup del file precedente creato", os.path.exists(copia + ".bak"))

        # Rilettura da disco: quello che il motore trovera' al prossimo avvio.
        with open(copia) as fh:
            su_disco = json.load(fh)
        check("salvato su disco", su_disco["gboard"]["device"] == "iCON G_Boar")
        check("file leggibile come JSON valido", isinstance(su_disco, dict))

        print("\nrimozione di una mappatura")
        # Due righe sul phaser/flanger come nel file che aveva il bug: PC 2 sul
        # canale 9 va al flanger, il phaser sta sul canale 1.
        m._write_midi(m._validate_midi({"triggers": {
            "mod.flanger": {"kind": "pc", "num": 2, "channel": 9},
            "mod.phaser": {"kind": "pc", "num": 2, "channel": 1}}}))
        config = {"triggers": {
            "mod.flanger": None,
            "mod.phaser": {"kind": "pc", "num": 2, "channel": 1}}}
        dopo = m._write_midi(m._validate_midi(config))
        check("la riga tolta sparisce dal file", "mod.flanger" not in dopo["triggers"],
              str(sorted(dopo["triggers"])))
        check("la riga tenuta resta", dopo["triggers"].get("mod.phaser", {}).get("num") == 2,
              str(dopo["triggers"]))
        with open(copia) as fh:
            su_disco = json.load(fh)
        check("rimozione scritta su disco", "mod.flanger" not in su_disco["triggers"],
              str(sorted(su_disco.get("triggers", {}))))

        print("\n%s: %d verifiche, %d fallite" %
              ("FALLITO" if falliti else "PASSATO", verifiche, len(falliti)))
        return 1 if falliti else 0
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
