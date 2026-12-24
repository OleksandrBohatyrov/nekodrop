# SPDX-License-Identifier: GPL-3.0-or-later
"""Build a test-only copy of the exact winawdl client. Never patch a checkout."""
from hashlib import sha256
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

win, owl, output = map(Path, sys.argv[1:4])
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
    if len(sys.argv) == 5:
        tap = Path(sys.argv[4])
        for name, digest in {
            "radiotap.c": "b3081a6c48957fdb56072d56d6e0004d9737d804c3d6ad0dda336f910271f607",
            "radiotap.h": "9a2e1e943a072999576a760fb68675f550aa1cc6a2550f6ea3546a044b8c4097",
            "radiotap_iter.h": "d2a4f61ea78a98879f75e2b42d6cb1093e5841c19a65d15b706d588267b73043",
            "platform.h": "9cc6dde75147b102c94c629f15315f79fc7ef6e87935af0a9a9af29100c2dce0",
        }.items():
            data = (tap / name).read_bytes().replace(b"\r\n", b"\n")
            if sha256(data).hexdigest() != digest:
                sys.exit(f"Expected clean radiotap 94984dd8: {name}")
            # EXT is bit 31. Use an unsigned mask in the test parser.
            if name == "radiotap.c":
                for shift in (b"1<<IEEE80211_RADIOTAP_EXT", b"1 << IEEE80211_RADIOTAP_EXT"):
                    data = data.replace(shift, b"1u << IEEE80211_RADIOTAP_EXT")
                # Windows is LLP64. Keep pointer arithmetic full width and
                # carry byte pointers into the parser's unaligned accessors.
                data = data.replace(b"(unsigned long)iterator->", b"(uintptr_t)iterator->")
                for field in (b"it_len", b"it_present"):
                    data = data.replace(b"&radiotap_header->" + field,
                        b"((uint8_t *)radiotap_header + offsetof(struct ieee80211_radiotap_header, "
                        + field + b"))")
                data = data.replace(b"_next_bitmap++;", b"_next_bitmap += sizeof(uint32_t);")
            if name == "radiotap_iter.h":
                data = data.replace(b"uint32_t *_next_bitmap;", b"uint8_t *_next_bitmap;")
            (output / name).write_bytes(data)
        shutil.copytree(root / "upstream/owl/src", output / "owl", dirs_exist_ok=True)
        # discovery.c supplies clock_time_us for the entire simulated session.
        state = output / "owl/state.c"
        code = state.read_text(encoding="utf-8")
        start = code.index("uint64_t clock_time_us() {")
        end = code.index("\n}", start) + 2
        state.write_text(code[:start] + code[end:], encoding="utf-8")
        # TLVs need not start at a naturally aligned address. Retain the
        # existing bounds checks and endianness without typed pointer loads.
        wire = output / "owl/wire.c"
        code = wire.read_text(encoding="utf-8")
        for width in (16, 32):
            for endian in ("le", "be"):
                convert = f"{endian}{width}toh"
                old = f"*value = {convert}(*(uint{width}_t *) (buf->data + offset));"
                if code.count(old) != 1:
                    sys.exit(f"Review OWL wire.c {convert}")
                code = code.replace(old, "{\n\t\t\t" + f"uint{width}_t raw;\n"
                                    "\t\t\tmemcpy(&raw, buf->data + offset, sizeof(raw));\n"
                                    f"\t\t\t*value = {convert}(raw);\n\t\t}}")
        wire.write_text(code, encoding="utf-8")
        shutil.copytree(root / "awdl/compat", output / "compat", dirs_exist_ok=True)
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
