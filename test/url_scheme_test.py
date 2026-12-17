#!/usr/bin/env python3
"""I4: mapping dell'URL scheme namzero:// e presenza dello schema nel bundle.

Controlla (senza GUI, senza app avviata):
  1. la funzione _open_instance_url del front-end mac produce l'URL HTTP
     giusto (?instance=<iid> sulla porta della web app);
  2. il bundle dist/namzero-lite.app dichiara CFBundleURLSchemes [namzero]
     (il build-mac.sh lo scrive nel plist).

Uso: python3 test/url_scheme_test.py [percorso-app]
"""
import importlib.util
import json
import os
import sys

QUI = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(QUI)
APP = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    REPO, "dist/namzero-lite.app")

falliti = []
verifiche = 0


def check(nome, cond, dettaglio=""):
    global verifiche
    verifiche += 1
    tag = "ok  " if cond else "FAIL"
    print("  %s %s %s" % (tag, nome, dettaglio if not cond else ""))
    if not cond:
        falliti.append(nome)


def main():
    # 1) mapping URL: la copia che gira davvero e' quella nel bundle (dove
    #    front-end e launcher condiviso stanno nella stessa directory). La
    #    copia nel repo non basta da sola: sta in packaging/macos e il
    #    launcher sta in packaging/launcher.
    cand = [
        os.path.join(APP, "Contents/Resources/app/namzero-lite-mac.py"),
        os.path.join(REPO, "packaging/macos/namzero-lite-mac.py"),
    ]
    src = next((c for c in cand if os.path.exists(c)), None)
    if src is None:
        print("  SKIP mapping: nessuna copia di namzero-lite-mac.py trovata")
    else:
        try:
            spec = importlib.util.spec_from_file_location("nz_mac", src)
            mod = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(mod)
            os.environ["NAMZERO_WEB_PORT"] = "8091"
            check("namzero://instance/42-1 -> http con instance",
                  mod._open_instance_url("namzero://instance/42-1")
                  == "http://127.0.0.1:8091/?instance=42-1",
                  mod._open_instance_url("namzero://instance/42-1"))
            check("URL estranea -> vuota",
                  mod._open_instance_url("https://x.y") == "")
            check("iid vuoto -> vuota",
                  mod._open_instance_url("namzero://instance/") == "")
        except ImportError as exc:
            print("  SKIP mapping (PyObjC assente qui): %s" % exc)

    # 2) plist del bundle
    plist = os.path.join(APP, "Contents", "Info.plist")
    if not os.path.exists(plist):
        print("  SKIP plist: bundle %s assente (lancia scripts/build-mac.sh)"
              % APP)
    else:
        try:
            import plistlib
            with open(plist, "rb") as f:
                d = plistlib.load(f)
            types = d.get("CFBundleURLTypes", [])
            schemes = [s for t in types for s in t.get("CFBundleURLSchemes", [])]
            check("bundle dichiara lo scheme namzero", "namzero" in schemes,
                  str(schemes))
        except Exception as exc:
            check("plist leggibile", False, str(exc))

    print()
    if falliti:
        print("FALLITI: %s" % ", ".join(falliti))
        return 1
    print("tutti i %d controlli passati" % verifiche)
    return 0


if __name__ == "__main__":
    sys.exit(main())
