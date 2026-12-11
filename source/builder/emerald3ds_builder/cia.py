"""The installable CIA: the release's engine-only game plus the player's data pack.

A release's payload/cia/ folder holds what makerom needs that is not game
data, all of it the port's own:

    HnS3DS.elf     the game's executable (no game data, no debug symbols)
    HnS3DS.smdh    its HOME Menu icon and titles
    banner.bnr     its HOME Menu banner (the port's art and jingle)
    hns3ds.rsf     the makerom spec
    romfs/         the engine files of the RomFS (asset index, relocation
                   tables, shaders, ABI): the same as the 3DSX's

The builder adds the data pack it generated from the player's ROM to that
RomFS as romfs:/hns3ds.pak (3ds_port/src/3ds_data.c looks there first) and
runs makerom, bundled for Windows in payload/tools/ (MIT, 3DSGuy's
Project_CTR) or found on PATH elsewhere. The CIA is written on the player's
own computer and never leaves it.
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from . import product
from .errors import BuilderError

CIA_FILES = ("%s.elf" % product.APP_FILE, "%s.smdh" % product.APP_FILE, "banner.bnr", "hns3ds.rsf")


def find_makerom(payload_root: Path) -> Path:
    names = ["makerom.exe"] if os.name == "nt" else ["makerom"]
    for name in names:
        for folder in (payload_root / "tools", payload_root.parent / "tools"):
            if (folder / name).is_file():
                return folder / name
    found = shutil.which("makerom")
    if found:
        return Path(found)
    raise BuilderError("makerom was not found, so the CIA cannot be made.",
                       "On Windows it comes with the release (payload/tools/makerom.exe). On "
                       "Linux or macOS install makerom (3DSGuy's Project_CTR) on your PATH, or "
                       "use Install to SD card instead.", code="makerom_missing")


def check_cia_payload(cia_dir: Path) -> None:
    missing = [n for n in CIA_FILES if not (cia_dir / n).is_file()]
    if not (cia_dir / "romfs").is_dir():
        missing.append("romfs/")
    if missing:
        raise BuilderError("This release cannot make a CIA (%s missing)." % ", ".join(missing),
                           "Extract the whole ZIP again and run the builder from there.",
                           code="payload_incomplete")


def cia_version(cia_dir: Path) -> int:
    """The title version FBI shows (the build number), from payload/cia/version.txt."""
    try:
        return int((cia_dir / "version.txt").read_text(encoding="ascii").strip())
    except (OSError, ValueError):
        return 0


def build_cia(payload_root: Path, pak_path: Path, out_cia: Path, progress=None) -> Path:
    """Write out_cia from payload_root/cia/ and the generated data pack."""
    cia_dir = payload_root / "cia"
    check_cia_payload(cia_dir)
    makerom = find_makerom(payload_root)
    out_cia = Path(out_cia)
    out_cia.parent.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix=product.TEMP_PREFIX + "cia-"))
    try:
        if progress:
            progress(0.0, "Preparing the CIA")
        shutil.copytree(cia_dir / "romfs", work / "romfs")
        shutil.copy2(pak_path, work / "romfs" / product.PAK_NAME)
        for name in CIA_FILES:
            shutil.copy2(cia_dir / name, work / name)
        if progress:
            progress(0.2, "Writing the CIA (makerom)")
        tmp = work / "out.cia"
        cmd = [str(makerom), "-f", "cia", "-o", str(tmp), "-target", "t", "-exefslogo",
               "-rsf", "hns3ds.rsf", "-elf", CIA_FILES[0], "-banner", "banner.bnr",
               "-icon", CIA_FILES[1], "-ver", str(cia_version(cia_dir))]
        flags = getattr(subprocess, "CREATE_NO_WINDOW", 0) if sys.platform == "win32" else 0
        try:
            result = subprocess.run(cmd, cwd=work, capture_output=True, text=True, creationflags=flags)
        except OSError as exc:
            raise BuilderError("makerom could not be started.", str(exc), code="makerom_failed") from exc
        if result.returncode != 0 or not tmp.is_file():
            detail = (result.stderr or result.stdout or "").strip()[-800:]
            raise BuilderError("makerom could not write the CIA.", detail, code="makerom_failed")
        if progress:
            progress(0.9, "Saving the CIA")
        part = out_cia.with_name(out_cia.name + ".partial")
        shutil.copyfile(tmp, part)
        os.replace(part, out_cia)
        if progress:
            progress(1.0, "CIA written")
        return out_cia
    finally:
        shutil.rmtree(work, ignore_errors=True)
