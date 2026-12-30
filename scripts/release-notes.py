#!/usr/bin/env python3
"""Genera le note markdown di una release GitHub.

Uso:
    scripts/release-notes.py <versione> <cartella-asset>

Il testo viene dalla sezione `## [<versione>]` di CHANGELOG.md. In coda
aggiunge la tabella dei pacchetti presenti nella cartella (riconosciuti dal
nome) e i loro checksum SHA-256, cosi' le note pubblicate su GitHub
descrivono esattamente i file allegati.
"""
import hashlib
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
CHANGELOG = REPO / "CHANGELOG.md"


def changelog_section(version):
    """Restituisce il corpo della sezione della versione, senza l'intestazione."""
    lines = CHANGELOG.read_text(encoding="utf-8").splitlines()
    start = None
    heading = re.compile(r"^## \[" + re.escape(version) + r"\]")
    for i, line in enumerate(lines):
        if start is None:
            if heading.match(line):
                start = i + 1
        elif line.startswith("## ["):
            return "\n".join(lines[start:i]).strip()
    if start is None:
        return None
    return "\n".join(lines[start:]).strip()


def platform_label(filename):
    if filename.endswith(".deb"):
        if "_amd64" in filename:
            return "Linux desktop (amd64)"
        if "_arm64" in filename:
            return "Raspberry Pi (arm64)"
        return "Linux (.deb)"
    if filename.endswith(".pkg"):
        if "macos-x86_64" in filename:
            return "macOS (Intel x86_64)"
        if "macos-arm64" in filename:
            return "macOS (Apple Silicon arm64)"
        return "macOS (.pkg)"
    if filename.endswith(".zip"):
        return "Archivio ZIP"
    return "Pacchetto"


def sha256(path):
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    if len(sys.argv) != 3:
        sys.exit("uso: release-notes.py <versione> <cartella-asset>")
    version, asset_dir = sys.argv[1], Path(sys.argv[2])

    section = changelog_section(version)
    if section is None:
        sys.exit(f"errore: CHANGELOG.md non contiene una sezione ## [{version}]")

    assets = sorted(
        p for p in asset_dir.iterdir()
        if p.is_file() and p.name != "SHA256SUMS" and not p.name.startswith(".")
    )
    if not assets:
        sys.exit(f"errore: nessun pacchetto in {asset_dir}")

    out = [section, "", "## Pacchetti", "", "| Piattaforma | File |", "|---|---|"]
    for p in assets:
        out.append(f"| {platform_label(p.name)} | `{p.name}` |")
    out += ["", "### Checksum (SHA-256)", "", "```"]
    for p in assets:
        out.append(f"{sha256(p)}  {p.name}")
    out += ["```", ""]
    sys.stdout.write("\n".join(out))


if __name__ == "__main__":
    main()
