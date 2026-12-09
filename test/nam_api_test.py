#!/usr/bin/env python3
"""Test della parte server di "Run A2 Full" e della cancellazione file.

Copre le cose che si rompono in silenzio:
  1. l'opzione globale: default false, scrittura che conserva il resto di
     presets.json (audio, eq, preset...) e tipo non-boolean rifiutato;
  2. la cancellazione di modelli/IR: percorso validato (niente "..", niente
     sottodirectory), 404 su file assente, 409 con l'elenco dei preset che lo
     citano finche' non si passa force.

Non serve un motore: le funzioni si importano dal server e ROOT punta a una
directory temporanea.

Uso:  python3 test/nam_api_test.py [-v]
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
    spec = importlib.util.spec_from_file_location("nz_server_nam", SERVER)
    modulo = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(modulo)
    return modulo


def main():
    root = tempfile.mkdtemp(prefix="namzero-nam-test-")
    try:
        cfg_dir = os.path.join(root, "config")
        preset_dir = os.path.join(cfg_dir, "presets")
        models = os.path.join(root, "models")
        irs = os.path.join(root, "irs")
        for d in (cfg_dir, preset_dir, models, irs):
            os.makedirs(d, exist_ok=True)

        # presets.json con altre opzioni: la scrittura non deve perderle.
        with open(os.path.join(cfg_dir, "presets.json"), "w") as f:
            json.dump({"audio": {"device": "hw:XTONE", "buffer": 64},
                       "eq": {"on": True, "gains": [0, 1, 2, 3, 4],
                              "volume_db": 6.0},
                       "slots": ["presets/uno.json"]}, f)

        # Due preset: uno usa il modello, uno l'IR, uno nessuno dei due.
        with open(os.path.join(preset_dir, "uno.json"), "w") as f:
            json.dump({"slots": {"amp": {"file": "models/usa.nam", "on": True}}}, f)
        with open(os.path.join(preset_dir, "due.json"), "w") as f:
            json.dump({"slots": {"ir": {"file": "irs/cassa.wav", "on": True}}}, f)
        with open(os.path.join(preset_dir, "tre.json"), "w") as f:
            json.dump({"slots": {"amp": {"file": "models/altro.nam"}}}, f)

        for name in ("usa.nam", "libero.nam", "altro.nam"):
            open(os.path.join(models, name), "wb").write(b"x")
        open(os.path.join(irs, "cassa.wav"), "wb").write(b"x")

        m = carica_server(root)

        print("Run A2 Full")
        check("default false", m.nam_config() == {"full": False},
              str(m.nam_config()))
        m._write_nam(True)
        check("letto true", m.nam_config() == {"full": True})
        with open(os.path.join(cfg_dir, "presets.json")) as f:
            raw = json.load(f)
        check("nam.full scritto", raw.get("nam", {}).get("full") is True)
        check("audio conservato", raw.get("audio", {}).get("device") == "hw:XTONE")
        check("eq conservato", raw.get("eq", {}).get("gains") == [0, 1, 2, 3, 4])
        check("slots conservato", raw.get("slots") == ["presets/uno.json"])
        m._write_nam(False)
        check("torna false", m.nam_config() == {"full": False})
        # Un blocco malformato non deve far esplodere la lettura.
        raw["nam"] = {"full": "si"}
        with open(os.path.join(cfg_dir, "presets.json"), "w") as f:
            json.dump(raw, f)
        check("tipo sbagliato -> false", m.nam_config() == {"full": False})

        print("elenco preset che usano un file")
        check("modello in uso", m.presets_using_file("models", "usa.nam") == ["uno"],
              str(m.presets_using_file("models", "usa.nam")))
        check("modello libero", m.presets_using_file("models", "libero.nam") == [])
        check("IR in uso", m.presets_using_file("irs", "cassa.wav") == ["due"],
              str(m.presets_using_file("irs", "cassa.wav")))

        print("cancellazione")
        payload, code = m.delete_file("models", "libero.nam")
        check("file libero cancellato", code == 200 and payload.get("ok"),
              "%s %s" % (code, payload))
        check("sparito dal disco",
              not os.path.exists(os.path.join(models, "libero.nam")))

        payload, code = m.delete_file("models", "usa.nam")
        check("in uso -> 409", code == 409 and payload.get("used_by") == ["uno"],
              "%s %s" % (code, payload))
        check("non cancellato", os.path.exists(os.path.join(models, "usa.nam")))

        payload, code = m.delete_file("models", "usa.nam", force=True)
        check("force -> 200", code == 200 and payload.get("ok"),
              "%s %s" % (code, payload))
        check("cancellato davvero",
              not os.path.exists(os.path.join(models, "usa.nam")))

        payload, code = m.delete_file("models", "manca.nam")
        check("assente -> 404", code == 404, str(code))
        payload, code = m.delete_file("models", "../config/presets.json")
        check("traversal rifiutato", code == 400, str(code))
        check("presets.json intatto",
              os.path.exists(os.path.join(cfg_dir, "presets.json")))
        payload, code = m.delete_file("models", "cassa.wav")
        check("estensione sbagliata -> 400", code == 400, str(code))
        payload, code = m.delete_file("altro", "x.nam")
        check("kind sconosciuto -> 400", code == 400, str(code))
        payload, code = m.delete_file("irs", "cassa.wav", force=True)
        check("IR cancellata", code == 200, str(code))

        if falliti:
            print("\n%d controlli falliti: %s" % (len(falliti), ", ".join(falliti)))
            return 1
        print("\n%d controlli superati" % verifiche)
        return 0
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
