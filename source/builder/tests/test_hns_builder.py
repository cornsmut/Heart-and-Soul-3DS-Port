"""Heart & Soul 3DS: the ROM check and the CIA step, on synthetic data only."""

import hashlib
import os
import stat
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from emerald3ds_builder import cia, product  # noqa: E402
from emerald3ds_builder import rom as romlib  # noqa: E402
from emerald3ds_builder.errors import BuilderError  # noqa: E402

BIG = 32 * 1024 * 1024


def fake_rom(title: bytes, fill: int = 0x11) -> bytes:
    data = bytearray(b"\xff" * BIG)
    data[0:0x100] = bytes([fill]) * 0x100
    data[0xA0:0xAC] = title.ljust(12, b"\0")
    data[0xAC:0xB0] = b"BPEE"
    data[20 * 1024 * 1024] = 0  # an expansion build is larger than 16 MiB
    return bytes(data)


class RomCheck(unittest.TestCase):
    def check(self, data: bytes, supported):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "rom.gba"
            path.write_bytes(data)
            return romlib.load_rom(path, supported)

    def test_accepts_the_recipes_rom_trimmed(self):
        data = fake_rom(b"POKEMON HNS")
        sha = hashlib.sha1(data).hexdigest()
        rom = self.check(data.rstrip(b"\xff"), (sha,))
        self.assertEqual(rom.sha1, sha)
        self.assertEqual(len(rom.data), BIG)

    def test_other_hns_version(self):
        want = hashlib.sha1(fake_rom(b"POKEMON HNS", 0x22)).hexdigest()
        with self.assertRaises(BuilderError) as ctx:
            self.check(fake_rom(b"POKEMON HNS"), (want,))
        self.assertEqual(ctx.exception.code, "rom_other_version")
        self.assertIn(product.HNS_VERSION, str(ctx.exception))

    def test_unpatched_emerald_by_hash(self):
        want = hashlib.sha1(fake_rom(b"POKEMON HNS", 0x22)).hexdigest()
        data = fake_rom(b"POKEMON EMER")
        orig = product.EMERALD_SHA1
        try:
            product.EMERALD_SHA1 = hashlib.sha1(data).hexdigest()
            with self.assertRaises(BuilderError) as ctx:
                self.check(data, (want,))
        finally:
            product.EMERALD_SHA1 = orig
        self.assertEqual(ctx.exception.code, "rom_unpatched")
        self.assertIn(product.HNS_PATCH, str(ctx.exception))

    def test_something_else(self):
        want = hashlib.sha1(fake_rom(b"POKEMON HNS", 0x22)).hexdigest()
        with self.assertRaises(BuilderError) as ctx:
            self.check(fake_rom(b"SOMETHING"), (want,))
        self.assertEqual(ctx.exception.code, "rom_unsupported")

    def test_reference_rom_pads(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "rom.gba"
            path.write_bytes(fake_rom(b"POKEMON HNS").rstrip(b"\xff"))
            ref = romlib.load_reference_rom(path)
        self.assertEqual(ref.title, "POKEMON HNS")
        self.assertEqual(len(ref.data), BIG)


FAKE_MAKEROM = """#!/usr/bin/env python3
import sys, pathlib
args = sys.argv[1:]
out = pathlib.Path(args[args.index("-o") + 1])
romfs = pathlib.Path("romfs")
listing = sorted(p.relative_to(romfs).as_posix() for p in romfs.rglob("*") if p.is_file())
pak = (romfs / "hns3ds.pak").read_bytes()
for flag in ("-elf", "-banner", "-icon", "-rsf"):
    assert pathlib.Path(args[args.index(flag) + 1]).is_file(), flag
out.write_text("CIA\\n" + "\\n".join(listing) + "\\nver " + args[args.index("-ver") + 1] + "\\n"
               + pak.decode())
"""


@unittest.skipIf(os.name == "nt", "the stand-in makerom is a script")
class CiaStep(unittest.TestCase):
    def make_payload(self, root: Path) -> None:
        c = root / "cia"
        (c / "romfs" / "engine").mkdir(parents=True)
        (c / "romfs" / "engine" / "abi.bin").write_bytes(b"abcd")
        for name in cia.CIA_FILES:
            (c / name).write_bytes(b"x")
        (c / "version.txt").write_text("551\n")
        tools = root / "tools"
        tools.mkdir()
        mk = tools / "makerom"
        mk.write_text(FAKE_MAKEROM)
        mk.chmod(mk.stat().st_mode | stat.S_IEXEC)

    def test_pak_goes_into_the_romfs(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            payload = tmp / "payload"
            self.make_payload(payload)
            pak = tmp / "x.pak"
            pak.write_text("PACK")
            out = cia.build_cia(payload, pak, tmp / "out" / product.CIA_NAME)
            text = out.read_text().splitlines()
            self.assertEqual(text[0], "CIA")
            self.assertIn("engine/abi.bin", text)
            self.assertIn(product.PAK_NAME, text)
            self.assertIn("ver 551", text)
            self.assertEqual(text[-1], "PACK")
            # the payload itself is never changed
            self.assertFalse((payload / "cia" / "romfs" / product.PAK_NAME).exists())

    def test_missing_payload_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            payload = Path(tmp) / "payload"
            self.make_payload(payload)
            (payload / "cia" / "banner.bnr").unlink()
            with self.assertRaises(BuilderError) as ctx:
                cia.build_cia(payload, Path(tmp) / "none.pak", Path(tmp) / "o.cia")
            self.assertEqual(ctx.exception.code, "payload_incomplete")


class ZlibRecipeAndIntroMap(unittest.TestCase):
    def test_container_round_trip(self):
        from emerald3ds_builder import recipe as rcp
        r = rcp.Recipe(engine_abi=5, rom_sha1="ab" * 20, release="t", literals=b"xyz" * 50,
                       entries=[{"path": "a.bin", "size": 3, "crc": 0, "ops": [["L", 0, 3]]}],
                       container="zlib")
        data = r.to_bytes()
        self.assertEqual(data[:8], rcp.MAGIC_ZLIB)
        back = rcp.Recipe.from_bytes(data)
        self.assertEqual((back.container, back.literals, back.entries), ("zlib", r.literals, r.entries))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "r.recipe"
            path.write_bytes(data)
            self.assertEqual(rcp.recipe_rom_sha1(path), "ab" * 20)

    def test_intro_map_op(self):
        import struct
        import zlib
        from emerald3ds_builder import introscene, recipe as rcp
        tiles = bytes(32) + bytes([0x21] * 32)          # tile 1: colour 1 and 2
        tilemap = struct.pack("<H", 0x3001) + bytes(2 * 1023)  # (0,0): tile 1, bank 3
        inputs = {introscene.TILES: tiles, **{m: tilemap for m in introscene.MAPS}}
        words = [0x80000000 | 0x5A, (2 << 16) | (0 << 8) | 0, (1 << 16) | (0 << 8) | 1, (0 << 16) | (9 << 8) | 9]
        mapping = struct.pack("<4I", *words)
        want = bytes([0x5A, 0x31, 0x32, 0xFF])
        entry = {"path": "stage/leaves.bin", "size": 4, "crc": zlib.crc32(want), "ops": [["I", 0, 16]]}
        self.assertEqual(rcp.build_entry(entry, b"", mapping, [], inputs), want)
        with self.assertRaises(rcp.RecipeError):
            rcp.build_entry(entry, b"", mapping, [], {})


if __name__ == "__main__":
    unittest.main()
