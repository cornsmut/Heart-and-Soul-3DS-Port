"""Command line: the same build the window runs, for scripts, CI and Linux/macOS.

    hns3ds-builder cia     --rom pokemonHnS.gba --output DIR   (DIR/HnS3DS.cia)
    hns3ds-builder build   --rom pokemonHnS.gba --output DIR   (DIR/3ds/hns3ds/)
    hns3ds-builder install --rom pokemonHnS.gba --sd E:\\
    hns3ds-builder verify  --pak FILE
    hns3ds-builder detect

The ROM is Pokemon Emerald (USA, Europe) patched with the official
pokemonHnS_v2.0.6.ups. cia writes the installable game (install it with FBI);
build and install write the Homebrew Launcher version (3DSX + data pack).
"""

from __future__ import annotations

import argparse
import shutil
import sys
import tempfile
from pathlib import Path

from . import __version__, followers, pak, product
from .build import Payload, build_pack, default_payload
from .cia import build_cia
from .errors import BuilderError
from .install import APP_DIR, find_sd_cards, install
from .recipe import Recipe


def _progress(fraction: float, message: str) -> None:
    sys.stdout.write("\r[%3d%%] %-72s" % (int(fraction * 100), message))
    sys.stdout.flush()
    if fraction >= 1.0:
        sys.stdout.write("\n")


def cmd_build(args) -> int:
    payload = Payload(args.payload)
    out_dir = Path(args.output) / APP_DIR
    out_dir.mkdir(parents=True, exist_ok=True)
    info = build_pack(Path(args.rom), payload, out_dir / product.PAK_NAME, _progress, args.keep_workdir)
    print("Times (%s): %s" % (info["rom"], ", ".join("%s %.1f s" % t for t in info["timings"])))
    for exe in info["payload"].executables():
        if exe.exists():
            shutil.copy2(exe, out_dir / exe.name)
    print("Data pack: %d files, %.1f MiB, release %s" % (info["entries"], info["bytes"] / 1048576,
                                                         info["release"]))
    if info.get("followers"):
        f = info["followers"]
        print("Followers: %d sprites, %d texts (%d downloaded)%s" % (f["sprites"], f.get("texts", 0), f["downloaded"],
              ", %d not available" % len(f["missing"]) if f["missing"] else ""))
    print("Copy the folder %s to the root of your SD card." % (Path(args.output) / "3ds"))
    return 0


def cmd_install(args) -> int:
    payload = Payload(args.payload)
    payload.check()
    sd = Path(args.sd)
    with tempfile.TemporaryDirectory(prefix=product.TEMP_PREFIX) as tmp:
        pak_path = Path(tmp) / product.PAK_NAME
        info = build_pack(Path(args.rom), payload, pak_path, _progress)
        files = {exe.name: exe for exe in info["payload"].executables()}
        files[product.PAK_NAME] = pak_path
        dest = install(sd, files, lambda f: _progress(f, "Copying to the SD card"))
    print("Installed to %s" % dest)
    return 0


def cmd_cia(args) -> int:
    payload = Payload(args.payload)
    payload.check(need_executables=False)
    out = Path(args.output)
    out = out / product.CIA_NAME if out.suffix.lower() != ".cia" else out
    with tempfile.TemporaryDirectory(prefix=product.TEMP_PREFIX) as tmp:
        pak_path = Path(tmp) / product.PAK_NAME
        info = build_pack(Path(args.rom), payload, pak_path, lambda f, m: _progress(f * 0.8, m))
        build_cia(info["payload"].root, pak_path, out, lambda f, m: _progress(0.8 + 0.2 * f, m))
    print("CIA: %s (%.1f MiB), release %s" % (out, out.stat().st_size / 1048576, info["release"]))
    print("Copy it to your SD card and install it with FBI.")
    return 0


def cmd_verify(args) -> int:
    payload = Payload(args.payload)
    with pak.PakReader(Path(args.pak)) as reader:
        # The pack names the ROM it was built from: check it against that variant.
        recipe = Recipe.load(payload.for_rom(reader.rom_sha1.hex()).recipe)
        count = reader.verify()
        expected = {pak.path_id(e["path"]): e for e in recipe.entries + recipe.generated}
        # The optional follower sprites (followers.py) are not the recipe's.
        try:
            optional = {pak.path_id(p) for p in followers.pack_paths()}
        except ImportError:  # a release without the Emerald 3DS follower sources
            optional = set()
        for pid, entry in reader.entries.items():
            if pid in optional:
                continue
            want = expected.get(pid)
            if want is None or want["crc"] != entry.crc32 or want["size"] != entry.raw_size:
                raise BuilderError("The data pack does not match this release.")
        if len(set(reader.entries) - optional) != len(expected) or reader.abi != recipe.engine_abi:
            raise BuilderError("The data pack does not match this release.")
    print("OK: %d entries, ABI %08x, release %s" % (count, recipe.engine_abi, recipe.release))
    return 0


def cmd_detect(args) -> int:
    cards = find_sd_cards()
    if not cards:
        print("No SD card with a 'Nintendo 3DS' folder was found.")
    for card in cards:
        print(card)
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="hns3ds-builder", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--version", action="version", version=__version__)
    ap.add_argument("--payload", type=Path, default=default_payload(),
                    help="folder with the release payload (default: next to the builder)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("cia", help="write the installable HnS3DS.cia into a folder")
    c.add_argument("--rom", required=True)
    c.add_argument("--output", required=True)
    b = sub.add_parser("build", help="write 3ds/hns3ds/ (3DSX and data pack) into a folder")
    b.add_argument("--rom", required=True)
    b.add_argument("--output", required=True)
    b.add_argument("--keep-workdir", action="store_true", help=argparse.SUPPRESS)
    i = sub.add_parser("install", help="install straight onto an SD card")
    i.add_argument("--rom", required=True)
    i.add_argument("--sd", required=True)
    v = sub.add_parser("verify", help="check a data pack against this release")
    v.add_argument("--pak", required=True)
    sub.add_parser("detect", help="list SD cards that look like a 3DS card")
    args = ap.parse_args(argv)
    try:
        return {"cia": cmd_cia, "build": cmd_build, "install": cmd_install, "verify": cmd_verify,
                "detect": cmd_detect}[args.cmd](args)
    except BuilderError as exc:
        sys.stdout.write("\n")
        print("Error: %s" % exc, file=sys.stderr)
        return 1
