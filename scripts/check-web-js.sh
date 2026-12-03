#!/usr/bin/env bash
# Controllo sintattico del JavaScript delle pagine web.
#
# Perche' esiste: una parentesi sbagliata in un <script> inline non fa fallire
# ne' la build C++ ne' i test, e la pagina resta *bianca e muta* - il motore
# suona, la UI non disegna niente. E' successo davvero, e il sintomo ("gli
# slider non rispondono") mandava a cercare un bug di logica mentre era solo
# una virgola. Questo controllo costa un secondo e lo intercetta subito.
#
# Usa node se c'e' (`node --check`); senza node salta con un avviso, cosi' non
# blocca chi non lo ha installato.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO"

if ! command -v node >/dev/null 2>&1; then
  echo "   controllo JS saltato: node non installato"
  exit 0
fi

python3 - "$@" <<'PY'
import glob
import io
import os
import re
import subprocess
import sys
import tempfile

files = sorted(glob.glob("web/*.html") + glob.glob("web/*.js"))
if not files:
    sys.exit(0)

errori = 0
for path in files:
    src = io.open(path, encoding="utf-8").read()
    blocchi = (re.findall(r"<script[^>]*>(.*?)</script>", src, re.S)
               if path.endswith(".html") else [src])
    for i, b in enumerate(blocchi):
        if not b.strip():
            continue
        with tempfile.NamedTemporaryFile("w", suffix=".js", delete=False,
                                         encoding="utf-8") as fh:
            fh.write(b)
            tmp = fh.name
        try:
            r = subprocess.run(["node", "--check", tmp], capture_output=True, text=True)
        finally:
            os.unlink(tmp)
        if r.returncode != 0:
            errori += 1
            dettaglio = (r.stderr.strip().splitlines() or ["?"])[:3]
            print("   ERRORE %s (blocco %d):" % (path, i))
            for riga in dettaglio:
                print("     " + riga)

if errori:
    print("   %d blocchi con errori di sintassi: la pagina resterebbe muta" % errori)
    sys.exit(1)
print("   JS valido (%d file)" % len(files))
PY
