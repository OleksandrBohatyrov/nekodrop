# SPDX-License-Identifier: GPL-3.0-or-later
"""Build a test-only copy of the exact winawdl client. Never patch a checkout."""
from hashlib import sha256
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

win, owl, output = map(Path, sys.argv[1:])
patch = Path(__file__).resolve().parents[4] / "scripts" / "patch-awdl.py"
pins = {
    "awdl/win/radio_client.c": "e82f7aff76aa16269a4098ab9ceb5e5b1aa4b74c65e7b6a06b43e3d2be9d27ca",
    "awdl/win/radio_client.h": "c42ef2850ebaeed2827a499664b9dad3bb47636980b09bcf968d93f20c68c79f",
    "awdl/win/frame_fixup.c": "8caf34ddb543e1cd151400863f1e58d355b0a4d0ed2c883aadf732a1e8575300",
    "awdl/win/frame_fixup.h": "aebabb792364b15fdd27a152ac0ccaec5cef49df3f716184dad22fcc165180bf",
    "radio/radio_link.h": "0d4d5367e4f0a853a013ba3aaa8ba244c0e92eaa76b2dd9de6ea8478c250bddf",
}
for name, digest in pins.items():
    if sha256((win / name).read_bytes().replace(b"\r\n", b"\n")).hexdigest() != digest:
        sys.exit(f"Expected clean winawdl 0db70315: {name}")

output.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(dir=output) as temp:
    root = Path(temp)
    shutil.copytree(win / "awdl", root / "awdl", ignore=shutil.ignore_patterns("build"))
    for folder in ("src", "daemon"):
        shutil.copytree(owl / folder, root / "upstream/owl" / folder)
    subprocess.run([sys.executable, "-I", str(patch), str(root)], check=True,
                   stdout=subprocess.DEVNULL)
    for name in pins:
        src = (win if name.startswith("radio/") else root) / name
        text = src.read_text(encoding="utf-8")
        if src.name == "radio_client.c":
            # Keep the actual reader, buffering, queue, events, writes and close.
            # Remove both ways of locating a system radio, including SHM fallback.
            for signature, body in (
                ("static HANDLE connect_pipe(void)", "extern HANDLE ax_endpoint;\n\treturn ax_endpoint;"),
                ("static void try_open_shm(struct radio_client *client, uint8_t cap)",
                 "(void)client;\n\tif (cap != 0) exit(3);"),
            ):
                start = text.index(signature + " {") + len(signature) + 2
                end = text.index("\n}", start)
                text = text[:start] + "\n\t" + body + text[end:]
            for forbidden in ("CreateFile", "OpenFileMapping", "OpenEvent", "MapViewOfFile"):
                if forbidden in text:
                    sys.exit(f"Unexpected endpoint lookup: {forbidden}")
        (output / src.name).write_text(text, encoding="utf-8")
