#!/usr/bin/env python3
"""Assemble the Heart & Soul 3DS builder: everything a player needs to make
HnS3DS.cia from their own ROM, and nothing derived from that ROM.

    python tools/build_hns_release.py --rom pokemonHnS.gba

--rom is the reference ROM: Pokemon Emerald (USA, Europe) patched with the
official pokemonHnS_v2.0.6.ups, the ROM players have. It is read to write the
recipe (where each game-data file lies in that ROM) and to audit the result;
it is never copied into the release.

Steps (3ds_port must already be built: `make` then this script's own
`make release-cia`):

1. `make release-cia` in 3ds_port: the engine-only executable (3DSX and the
   stripped ELF for makerom), its icon, the banner with the port's jingle, the
   makerom spec and the RomFS engine files;
2. the recipe (tools/gen_recipe.py) from the development build's staging and
   the reference ROM;
3. the console's recipe (tools/recipe_to_rcb.py), carried in the RomFS of
   the release's HnS3DS.cia and 3DSX: the game makes its data pack from the
   ROM on the SD card itself (3ds_port/src/3ds_rombuild.c), checked here to
   write the PC builder's pack byte for byte;
4. dist/HnS3DS-v<version>/: HnS3DS.cia (ready to install), "HnS3ds Builder.exe"
   (Go, builder/go: the data made on a PC instead), the same builder in Python
   for Linux and macOS, payload/ (executable, recipe, cia/, tools/makerom.exe)
   and README.txt;
5. dist/HnS3DS-v<version>.zip, then tools/release_audit.py over it
   with --rom (any run of the ROM's bytes fails), then SHA256SUMS.txt.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "3ds_port"
DIST = ROOT / "dist"
sys.path.insert(0, str(ROOT / "builder"))
from emerald3ds_builder import product  # noqa: E402
from emerald3ds_builder.rom import load_reference_rom  # noqa: E402

MAKEROM_EXE = PORT / "tools-bin" / "windows" / "makerom.exe"
MAKEROM_HOST = PORT / "tools-bin" / "makerom"
RCB_NAME = "hns3ds.rcb"
MAKEROM_SHA256 = "4cf0431e7c0a4fa82c85863e9f9411b120d9d7b208cb2b9a074a28ae02d3a787"
MAKEROM_URL = ("https://github.com/3DSGuy/Project_CTR/releases/download/makerom-v0.19.0/"
               "makerom-v0.19.0-win_x86_64.zip")
# The builder's own modules the player's build runs. followers_sources.py and
# web*.py are Emerald 3DS features Heart & Soul does not use.
BUILDER_MODULES = ["__init__.py", "__main__.py", "build.py", "cia.py", "cli.py", "errors.py",
                   "followers.py", "gui.py", "install.py", "introscene.py", "pak.py", "product.py", "recipe.py",
                   "rom.py", "smol.py", "voxel.py", "vtree.py"]

README = """Heart & Soul 3DS {version}
==========================

A native Nintendo 3DS port of Pokemon Heart & Soul that uses both screens.

This download does NOT contain the game. The game makes its own data, on your
3DS, from YOUR OWN Pokemon Heart & Soul {hns} ROM. The ROM is only read; it is
not uploaded, copied or changed.

What you need
-------------
- A Nintendo 3DS / 2DS family console with custom firmware (Luma3DS) and FBI.
- Your Pokemon Heart & Soul {hns} ROM: {emerald} (SHA-1 {emerald_sha1})
  patched with the official {patch} from
  {releases}
  (SHA-1 of the patched ROM: {rom_sha1})

Install (no computer needed beyond copying files)
-------------------------------------------------
1. Copy HnS3ds.cia and your ROM (the .gba file, any name) to the SD card.
   Put the ROM in the folder /3ds/hns3ds/ (make it if it isn't there).
2. Install HnS3ds.cia with FBI and start Heart & Soul 3DS from the HOME Menu.
3. The first start makes the game's data from your ROM (about a minute, once
   per release) and saves it as /3ds/hns3ds/hns3ds.pak. Then the game starts.
   Afterwards the ROM can stay or go; the next update needs it again.

The game also finds the ROM in the SD card's root, /roms/gba/, /roms/ or /gba/.

Updating: install the new HnS3ds.cia over the old one with the ROM still on
the SD card; the first start makes the new data. Saves are kept in
/3ds/hns3ds/ and are never touched by installing or updating.

Homebrew Launcher: {threedsx} in /3ds/hns3ds/ works the same way.
{pc_builder}
Legal
-----
Heart & Soul 3DS is an unofficial fan project, not affiliated with or endorsed
by Nintendo, Game Freak, Creatures or The Pokemon Company. Pokemon is a
trademark of its respective owners.

Credits (CREDITS-3DS.md): Pokemon Heart & Soul by LIL DILL and the Heart &
Soul team; Pokemon Emerald 3DS by Zallax and the Emerald 3DS contributors,
through jmurth1234's pokeemerald-expansion fork; RHH's pokeemerald-expansion
1.15.2; pret's pokeemerald. Ported to 3DS by Cornsmut, with help from AI
(Anthropic's Claude).
Licences of everything in this download: the LICENSES folder.
"""


def run(cmd, cwd=None):
    print("+ " + " ".join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], cwd=cwd, check=True)


def app_version() -> str:
    m = re.search(r"^APP_VERSION := (\S+)", (PORT / "Makefile").read_text(encoding="utf-8"), re.M)
    return m.group(1)


README_PC = """
Making the data on a computer instead (optional)
------------------------------------------------
"""
README_WINDOWS = """\
"HnS3ds Builder.exe" (Windows, nothing to install) makes a CIA with the data
already inside from your ROM: double-click it and choose the ROM, or drag the
ROM onto it; HnS3ds.cia is written next to the ROM. Windows may warn about an
unknown publisher the first time: choose "More info", then "Run anyway".
    "HnS3ds Builder.exe" pokemonHnS.gba -o D:\\HnS3ds.cia
Linux and macOS: the same builder in Python 3.11+, with makerom on your PATH:
    python3 -m emerald3ds_builder cia --rom pokemonHnS.gba --output OUT
"""
# Without the Windows builder (the default since hns604's release: it was
# never run on Windows).
README_PYTHON = """\
The builder in this download makes a CIA with the data already inside from
your ROM, on Windows, Linux or macOS. It needs Python 3.11+ and makerom on
your PATH:
    python3 -m emerald3ds_builder cia --rom pokemonHnS.gba --output OUT
"""


def make_cia(cia_dir: Path, out: Path) -> None:
    """The release CIA: the engine and the recipe, no game data."""
    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        shutil.copytree(cia_dir / "romfs", work / "romfs")
        for f in ("%s.elf" % product.APP_FILE, "%s.smdh" % product.APP_FILE, "banner.bnr", "hns3ds.rsf"):
            shutil.copy2(cia_dir / f, work / f)
        version = (cia_dir / "version.txt").read_text().strip()
        run([MAKEROM_HOST, "-f", "cia", "-o", out, "-target", "t", "-exefslogo", "-rsf", "hns3ds.rsf",
             "-elf", "%s.elf" % product.APP_FILE, "-banner", "banner.bnr", "-icon", "%s.smdh" % product.APP_FILE,
             "-ver", version], cwd=work)


def pak_files(path: Path):
    """A pack's header fields and every file (by id: type, CRC, bytes)."""
    from emerald3ds_builder.pak import PakReader
    with PakReader(path) as reader:
        reader.verify()
        files = {}
        for pid, entry in reader.entries.items():
            reader._file.seek(entry.offset)
            files[pid] = (entry.type, entry.crc32, reader._file.read(entry.raw_size))
        return (reader.schema, reader.abi, reader.rom_sha1), files


def check_go_builder(go: str, rom: Path, release_dir: Path, python: str) -> None:
    """HnS3ds Builder.exe's code (builder/go), compiled for this computer,
    must write the Python builder's pack byte for byte (hns810: it still wrote
    schema 1, which the console no longer takes)."""
    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        run([go, "build", "-trimpath", "-o", str(tmp / "gobuilder"), "."], cwd=ROOT / "builder" / "go")
        run([tmp / "gobuilder", rom, "--payload", (release_dir / "payload").resolve(), "--pak", tmp / "go.pak"])
        run([python, "-m", "emerald3ds_builder", "build", "--rom", rom, "--output", tmp / "pc"], cwd=release_dir)
        if sha256(tmp / "go.pak") != sha256(tmp / "pc" / "3ds" / "hns3ds" / product.PAK_NAME):
            raise SystemExit("build_hns_release: the Windows builder's pack differs from the Python builder's")
    print("build_hns_release: the Windows builder writes the Python builder's pack, byte for byte")


def check_console_build(rcb: Path, rom: Path, release_dir: Path, python: str) -> None:
    """The console's builder (3ds_port/src/3ds_rombuild.c, compiled for this
    computer) must write the PC builder's files: with the ROM in memory, and
    read from the file through the block cache as a console short of memory
    does. It writes them in the recipe's order, so the packs are compared
    file by file."""
    import tempfile
    os.environ["PYTHONDONTWRITEBYTECODE"] = "1"   # nothing written into the release folder
    run(["make", "-C", PORT, "build/rombuild_test.exe"])
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        run([python, "-m", "emerald3ds_builder", "build", "--rom", rom, "--output", tmp / "pc"], cwd=release_dir)
        want = pak_files(tmp / "pc" / "3ds" / "hns3ds" / product.PAK_NAME)
        for label, extra in (("in memory", []), ("through a 1 MiB cache", ["1024"])):
            run([PORT / "build" / "rombuild_test.exe", rcb, rom, tmp / "console.pak"] + extra)
            if pak_files(tmp / "console.pak") != want:
                raise SystemExit("build_hns_release: the console's pack (ROM %s) differs from the PC builder's" % label)
    print("build_hns_release: the console's builder writes the PC builder's files (ROM in memory, and from the file)")


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


# Pokemon Emerald patched with the official pokemonHnS_v2.0.6.ups.
OFFICIAL_HNS_206_SHA1 = "79ee6df0869c1773c8c6a5f764afc1f8d833d8bb"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rom", type=Path, required=True, help="the reference Heart & Soul ROM")
    ap.add_argument("--gba-elf", type=Path, default=ROOT / "pokehns.elf",
                    help="the GBA build's symbols for the recipe: its ELF when --rom is that build's ROM, "
                         "or for the official ROM a .syms listing from tools/relocate_gba_syms.py "
                         "(a Release-v2.0.6 GBA build's symbols moved to where they lie in it)")
    ap.add_argument("--python", default=sys.executable)
    ap.add_argument("--go", default="go", help="Go, to build the Windows builder (builder/go)")
    ap.add_argument("--make", default="make")
    ap.add_argument("--skip-make", action="store_true", help="dist/cia is already built")
    ap.add_argument("--pc-builder", action="store_true",
                    help="also ship the Python builder and what it builds a CIA from (payload/); left out by "
                         "default since 2.4.6: the console makes its own data")
    ap.add_argument("--windows-builder", action="store_true",
                    help="also ship HnS3DS Builder.exe and makerom.exe (untested on Windows); implies --pc-builder")
    ap.add_argument("--skip-recipe", action="store_true", help="dist/hns3ds.recipe is already written")
    ap.add_argument("--any-rom", action="store_true",
                    help="allow a ROM other than the official 2.0.6 (a test build: players' ROMs will not fit it)")
    args = ap.parse_args()

    version = app_version()
    ref = load_reference_rom(args.rom)
    if ref.title != product.HNS_HEADER_TITLE:
        raise SystemExit("build_hns_release: %s is not a Heart & Soul ROM (header %r)" % (args.rom, ref.title))
    # A release made from this tree's own GBA build (pokehns.gba) tells every
    # player their ROM is "another Heart & Soul version" (hns574-575).
    if ref.sha1 != OFFICIAL_HNS_206_SHA1 and not args.any_rom:
        raise SystemExit("build_hns_release: %s is not the official Heart & Soul 2.0.6 ROM (SHA-1 %s, want %s);"
                         " a release made from it fits no player's ROM (--any-rom for a test build;"
                         " the official ROM also needs --gba-elf pokemonHnS.syms, see builder/README.md)"
                         % (args.rom, ref.sha1, OFFICIAL_HNS_206_SHA1))
    if args.windows_builder:
        args.pc_builder = True
    if args.windows_builder and (not MAKEROM_EXE.is_file() or sha256(MAKEROM_EXE) != MAKEROM_SHA256):
        raise SystemExit("build_hns_release: %s missing or not the expected build; get it from %s"
                         % (MAKEROM_EXE, MAKEROM_URL))

    if not args.skip_make:
        run([args.make, "PYTHON=%s" % args.python, "release-cia"], cwd=PORT)
    recipe = PORT / "dist" / product.RECIPE_NAME
    if not args.skip_recipe:
        run([args.python, ROOT / "tools" / "gen_recipe.py", "--romfs", PORT / "romfs", "--rom", args.rom,
             "--out", recipe, "--release", version, "--report", PORT / "dist" / "recipe-literals.txt",
             "--elf", PORT / "build" / "emerald3ds_3dsx.elf", "--gba-elf", args.gba_elf,
             "--image-map", PORT / "build" / "gamedata_image.map",
             "--image-elf", PORT / "build" / "gamedata_image.elf",
             # No generator to run on the player's computer, and a container
             # the Go builder reads with Go's standard library.
             "--intro-map", "--container", "zlib"])

    # The console's recipe (tools/recipe_to_rcb.py): the game makes its data
    # pack from the ROM on the SD card itself (3ds_port/src/3ds_rombuild.c).
    rcb = PORT / "dist" / RCB_NAME
    run([args.python, ROOT / "tools" / "recipe_to_rcb.py", "--recipe", recipe, "--out", rcb])

    # The release ZIP and its folder (Cornsmut, 12-10; the version is in README.txt).
    # With the Windows builder it is the builder's package: the .exe and payload/.
    name = "HnS3ds-Builder" if args.windows_builder else "HnS3ds"
    out = DIST / name
    shutil.rmtree(out, ignore_errors=True)
    pkg = out / "emerald3ds_builder"
    pkg.mkdir(parents=True)
    for module in BUILDER_MODULES:
        shutil.copy2(ROOT / "builder" / "emerald3ds_builder" / module, pkg / module)
    init = pkg / "__init__.py"
    init.write_text(re.sub(r'__version__ = "[^"]*"', '__version__ = "%s"' % version,
                           init.read_text(encoding="utf-8")), encoding="utf-8")
    payload = out / "payload"
    payload.mkdir()
    for exe in ("%s.3dsx" % product.APP_FILE, "%s.smdh" % product.APP_FILE):
        shutil.copy2(PORT / "dist" / exe, payload / exe)
    shutil.copy2(recipe, payload / product.RECIPE_NAME)
    # The HOME Menu art: the release's own original art, never the
    # development builds' icon and banner, which use the game's.
    for release_file, dev_file in ((PORT / "dist" / "cia" / ("%s.smdh" % product.APP_FILE), PORT / "emerald3ds.smdh"),
                                   (PORT / "dist" / "cia" / "banner.bnr", PORT / "build" / "cia_banner.bnr")):
        if dev_file.exists() and release_file.read_bytes() == dev_file.read_bytes():
            raise SystemExit("build_hns_release: %s is the development art" % release_file.name)
    shutil.copytree(PORT / "dist" / "cia", payload / "cia")
    shutil.copy2(rcb, payload / "cia" / "romfs" / RCB_NAME)
    # The executables carry the recipe in their RomFS: the 3DSX here, and the
    # ready-to-install CIA at the top of the ZIP.
    devkitpro = Path(os.environ.get("DEVKITPRO", "/opt/devkitpro"))
    run([devkitpro / "tools" / "bin" / "3dsxtool", PORT / "build" / "emerald3ds_3dsx.elf",
         payload / ("%s.3dsx" % product.APP_FILE), "--smdh=%s" % (PORT / "dist" / ("%s.smdh" % product.APP_FILE)),
         "--romfs=%s" % (payload / "cia" / "romfs")])
    make_cia(payload / "cia", out / product.CIA_NAME)
    if args.windows_builder:
        (payload / "tools").mkdir()
        for f in ("makerom.exe", "makerom-LICENSE.txt", "PROVENANCE.txt"):
            shutil.copy2(MAKEROM_EXE.parent / f, payload / "tools" / f)
        # The Windows builder: one .exe, nothing to install (builder/go).
        env = dict(os.environ, GOOS="windows", GOARCH="amd64", CGO_ENABLED="0")
        subprocess.run([args.go, "build", "-trimpath", "-ldflags", "-s -w -X main.version=%s" % version,
                        "-o", str(out / "HnS3ds Builder.exe"), "."], cwd=ROOT / "builder" / "go", env=env, check=True)
    # The credits, and every licence the release's contents come with: the
    # Emerald 3DS port's MIT licence must go with its code, the MPL'd linker
    # script's source with the executable, Go's licence with the .exe.
    shutil.copy2(ROOT / "CREDITS-3DS.md", out / "CREDITS-3DS.md")
    lic = out / "LICENSES"
    lic.mkdir()
    for src in (ROOT / "LICENSE-PORT.md", ROOT / "THIRD_PARTY_NOTICES.md", PORT / "emerald3ds.ld.in"):
        shutil.copy2(src, lic / src.name)
    if args.windows_builder:
        goroot = subprocess.run([args.go, "env", "GOROOT"], capture_output=True, text=True, check=True).stdout.strip()
        shutil.copy2(Path(goroot) / "LICENSE", lic / "go-LICENSE.txt")
    (out / "README.txt").write_text(README.format(
        version=version, hns=product.HNS_VERSION, emerald=product.EMERALD_NAME,
        emerald_sha1=product.EMERALD_SHA1, patch=product.HNS_PATCH, releases=product.HNS_RELEASES,
        rom_sha1=ref.sha1,
        threedsx=("payload/%s.3dsx" if args.pc_builder else "%s.3dsx") % product.APP_FILE,
        pc_builder="" if not args.pc_builder else README_PC + (README_WINDOWS if args.windows_builder else README_PYTHON)).replace("\n", "\r\n"), encoding="utf-8")

    check_console_build(rcb, args.rom, out, args.python)
    if args.windows_builder:
        check_go_builder(args.go, args.rom, out, args.python)
    if not args.pc_builder:
        # The PC builder was only here to check the console's builder against:
        # the release is the CIA, the 3DSX for the Homebrew Launcher, the
        # README, the credits and the licences.
        for exe in ("%s.3dsx" % product.APP_FILE, "%s.smdh" % product.APP_FILE):
            shutil.move(str(payload / exe), str(out / exe))
        shutil.rmtree(payload)
        shutil.rmtree(pkg)

    archive = DIST / (name + ".zip")
    archive.unlink(missing_ok=True)
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for path in sorted(out.rglob("*")):
            if path.is_file():
                zf.write(path, (Path(name) / path.relative_to(out)).as_posix())
    run([args.python, ROOT / "tools" / "release_audit.py", "--zip", archive, "--strict", "--rom", args.rom])
    (DIST / "SHA256SUMS.txt").write_text("%s  %s\n" % (sha256(archive), archive.name), encoding="ascii")
    print("build_hns_release: %s (%.1f MiB)" % (archive, archive.stat().st_size / 1048576))
    return 0


if __name__ == "__main__":
    sys.exit(main())
