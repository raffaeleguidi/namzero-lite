#!/usr/bin/env python3
"""Genera le icone dell'app da un'immagine in assets/.

L'immagine sorgente e' un render quadrato 2048x2048 con il logo su una tile
arrotondata, a sua volta appoggiata su uno sfondo grigio. Per l'icona serve
solo la tile: qui si ritaglia, si arrotondano gli angoli (il ritaglio lascia
fuori i vertici dello sfondo) e si producono

    packaging/desktop/icons/hicolor/<N>x<N>/apps/namzero-lite.png
        set freedesktop per il pacchetto Debian (16..512)

    packaging/macos/namzero-lite.icns
        icona del bundle macOS, con il margine del 10% che Apple lascia
        intorno al contenuto nelle icone di Big Sur e successivi

Uso:
    python3 scripts/make-icons.py                     # immagine più piccola
    python3 scripts/make-icons.py --source FILE       # sorgente esplicita
    python3 scripts/make-icons.py --check             # solo verifica, no scrittura

Serve Pillow, ma solo per rigenerare le icone: la build (build-deb.sh,
build-mac.sh) usa i PNG e l'ICNS gia' prodotti e non importa Pillow.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASSETS = os.path.join(REPO, "assets")
LINUX_ROOT = os.path.join(REPO, "packaging", "desktop", "icons", "hicolor")
MAC_ICNS = os.path.join(REPO, "packaging", "macos", "namzero-lite.icns")

# Il set freedesktop che serve davvero: il menu applicazioni usa 32/48/64, la
# dock e le anteprime 128/256, le schermate HiDPI 512.
LINUX_SIZES = (16, 24, 32, 48, 64, 128, 256, 512)

# Ritaglio della tile dentro il canvas 2048x2048, in frazioni del lato.
# Misurato su assets/namzero-lite-logo-big.jpeg: li' il bordo della tile cade a
# ~0.104 e ~0.895; si sta qualche pixel dentro per non trascinare una riga
# dello sfondo grigio. Le altre due immagini hanno piu' margine grigio: con
# --source su quelle il ritaglio va rimisurato.
CROP = (0.108, 0.108, 0.892, 0.892)

# Raggio degli angoli in frazione del lato: e' quello della tile sorgente
# (~0,12) arrotondato al valore che si usa nelle icone macOS.
CORNER_RADIUS = 0.18

# Nelle icone macOS il contenuto occupa ~824/1024 del canvas: il resto e'
# margine trasparente. Senza, l'icona sembra piu' grande delle altre nel Dock.
MAC_CONTENT = 824 / 1024


def smallest_asset() -> str:
    """Il file piu' piccolo (in byte) fra le immagini di assets/.

    Le tre immagini hanno lo stesso lato (2048): a parita' di pixel conta la
    dimensione su disco, che varia con la compressione JPEG.
    """
    names = [
        os.path.join(ASSETS, n)
        for n in sorted(os.listdir(ASSETS))
        if n.lower().endswith((".jpeg", ".jpg", ".png"))
    ]
    if not names:
        raise SystemExit("make-icons: nessuna immagine in %s" % ASSETS)
    return min(names, key=os.path.getsize)


def load_tile(source: str, size: int):
    """Tile ritagliata, ridimensionata a size e con gli angoli arrotondati."""
    from PIL import Image, ImageDraw

    img = Image.open(source).convert("RGB")
    w, h = img.size
    box = (round(CROP[0] * w), round(CROP[1] * h),
           round(CROP[2] * w), round(CROP[3] * h))
    tile = img.crop(box).resize((size, size), Image.LANCZOS).convert("RGBA")

    # Maschera disegnata a 4x e ridotta: bordo netto senza scalettatura.
    scale = 4
    mask = Image.new("L", (size * scale, size * scale), 0)
    ImageDraw.Draw(mask).rounded_rectangle(
        (0, 0, size * scale - 1, size * scale - 1),
        radius=round(CORNER_RADIUS * size * scale),
        fill=255,
    )
    mask = mask.resize((size, size), Image.LANCZOS)
    tile.putalpha(mask)
    return tile


def write_linux(source: str) -> list[str]:
    written = []
    for n in LINUX_SIZES:
        out_dir = os.path.join(LINUX_ROOT, "%dx%d" % (n, n), "apps")
        os.makedirs(out_dir, exist_ok=True)
        out = os.path.join(out_dir, "namzero-lite.png")
        load_tile(source, n).save(out, "PNG", optimize=True)
        written.append(out)
    return written


def write_macos(source: str) -> str:
    """Costruisce l'ICNS con iconutil; senza macOS resta il PNG 1024."""
    from PIL import Image

    content = round(1024 * MAC_CONTENT)
    tile = load_tile(source, content)
    canvas = Image.new("RGBA", (1024, 1024), (0, 0, 0, 0))
    offset = (1024 - content) // 2
    canvas.paste(tile, (offset, offset), tile)

    if shutil.which("iconutil") is None:
        fallback = os.path.splitext(MAC_ICNS)[0] + "-1024.png"
        canvas.save(fallback, "PNG", optimize=True)
        print("make-icons: iconutil assente (non macOS): scritto %s" % fallback)
        return fallback

    with tempfile.TemporaryDirectory() as tmp:
        iconset = os.path.join(tmp, "namzero-lite.iconset")
        os.makedirs(iconset)
        # I nomi sono quelli che iconutil si aspetta; 512@2x e' il 1024.
        for base in (16, 32, 128, 256, 512):
            for suffix, factor in (("", 1), ("@2x", 2)):
                px = base * factor
                if px > 1024:
                    continue
                img = canvas if px == 1024 else canvas.resize(
                    (px, px), Image.LANCZOS)
                img.save(os.path.join(
                    iconset, "icon_%dx%d%s.png" % (base, base, suffix)), "PNG")
        if os.path.isfile(MAC_ICNS):
            os.remove(MAC_ICNS)   # iconutil non sovrascrive
        subprocess.run(
            ["iconutil", "-c", "icns", iconset, "-o", MAC_ICNS],
            check=True,
        )
    return MAC_ICNS


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="Genera le icone di namzero-lite")
    ap.add_argument("--source", help="immagine sorgente (default: la più piccola in assets/)")
    ap.add_argument("--check", action="store_true",
                    help="verifica che gli asset esistano, senza riscriverli")
    args = ap.parse_args(argv)

    source = args.source or smallest_asset()
    if not os.path.isfile(source):
        print("make-icons: manca %s" % source, file=sys.stderr)
        return 1

    if args.check:
        missing = [
            os.path.join(LINUX_ROOT, "%dx%d" % (n, n), "apps", "namzero-lite.png")
            for n in LINUX_SIZES
            if not os.path.isfile(
                os.path.join(LINUX_ROOT, "%dx%d" % (n, n), "apps", "namzero-lite.png"))
        ]
        if not os.path.isfile(MAC_ICNS):
            missing.append(MAC_ICNS)
        if missing:
            print("make-icons: mancano %d file" % len(missing), file=sys.stderr)
            return 1
        print("make-icons: icone presenti (%d PNG + ICNS)" % len(LINUX_SIZES))
        return 0

    print("sorgente: %s (%d byte)" % (source, os.path.getsize(source)))
    for path in write_linux(source):
        print("   %s" % os.path.relpath(path, REPO))
    print("   %s" % os.path.relpath(write_macos(source), REPO))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
