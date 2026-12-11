# Heart & Soul 3DS Builder

Turns the player's own Pokémon Heart & Soul 2.0.6 ROM (Pokémon Emerald (USA,
Europe) patched with the official `pokemonHnS_v2.0.6.ups`) into the game's
data pack, and the game into an installable `HnS3DS.cia`.

On Windows it's `HnS3DS Builder.exe` (`builder/go`, Go standard library
only; nothing to install): double-click it and choose the ROM, or drop the
ROM on it; `HnS3DS.cia` is written next to the ROM. The Python builder
below does the same on Linux and macOS, and writes byte-identical packs.

The builder grew out of the Emerald 3DS Builder and keeps its package name,
`emerald3ds_builder`. It needs only Python 3.11+ (tkinter for the window).

```
python -m emerald3ds_builder                                          # window
python -m emerald3ds_builder cia     --rom pokemonHnS.gba --output OUT     # OUT/HnS3DS.cia
python -m emerald3ds_builder build   --rom pokemonHnS.gba --output OUT     # OUT/3ds/hns3ds/
python -m emerald3ds_builder install --rom pokemonHnS.gba --sd E:\
python -m emerald3ds_builder verify  --pak FILE
```

## What a release holds, and what it never holds

A release (`tools/build_hns_release.py`) holds the port's own code and art,
the tools that build the game, and this builder:

| `payload/` | What it is |
|---|---|
| `HnS3DS.3dsx`, `.smdh` | the executable for the Homebrew Launcher, engine files only |
| `hns3ds.recipe` | where each game-data file lies in the player's ROM: offsets, sizes, CRCs, plus the port's own bytes (its widescreen art and tables) |
| `cia/` | what makerom needs for the CIA: the executable as a stripped ELF, its icon, the banner (the port's art and jingle), the makerom spec, the RomFS's engine files |
| `tools/makerom.exe` | CTR MAKEROM 0.19.0 (MIT), writes the CIA (only with `--windows-builder`; otherwise makerom from the PATH) |

It never holds the ROM or anything taken from it: `tools/release_audit.py
--rom` fails any file that shares a run of 40 or more bytes with the ROM
(the recipe is scanned for what it would reveal, not its compressed form).

## Making the recipe from the official ROM

The official 2.0.6 ROM was built by another compiler, so its objects sit a
few hundred bytes from where a GBA build of the same source puts them. The
recipe needs their real places:

```
git worktree add /tmp/hns206 Release-v2.0.6
make -C /tmp/hns206 hns            # a GBA gcc (xPack arm-none-eabi-gcc 13.3.1 was used)
python3 tools/relocate_gba_syms.py --elf /tmp/hns206/pokehns.elf \
    --rom-built /tmp/hns206/pokehns.gba --rom pokemonHnS.gba --out pokemonHnS.syms
python3 /tmp/claude-0/replay/fake_release.py --rom pokemonHnS.gba --gba-elf pokemonHnS.syms
```

With hns552 (2026-11-22): 59,559 objects found in the ROM; 2,412 literal bytes
in the game's own tables (fragments between pointers); the pack the builder
makes from the ROM is byte-identical to the development data.

## How a build runs

| Module | Role |
|---|---|
| `rom.py` | recognises the supported ROM (and says what to do with an unpatched Emerald or another Heart & Soul version) |
| `recipe.py` | recipe format; rebuilds one file from the ROM and checks its CRC |
| `smol.py` | the expansion's smol compression (recipe op S) |
| `introscene.py` | the intro scene and its pixel map (op I): the art round the leaves scene, `tools/gen_intro_map.py` traced from `gen_intro_margins.py` so no generator runs on the player's computer |
| `vtree.py`, `voxel.py` | rebuilds the generators' inputs from the ROM and runs them |
| `pak.py` | writes and reads the data pack |
| `build.py` | ROM → data pack |
| `cia.py` | data pack + `payload/cia/` → `HnS3DS.cia` (the pack goes into the CIA's RomFS as `romfs:/hns3ds.pak`) |
| `install.py` | SD card detection and installation |
| `cli.py`, `gui.py` | the two front ends |
| `product.py` | the names the builder, the release tools and the console share |

The console looks for the pack in its own RomFS first (a builder-made CIA),
then at `sdmc:/3ds/hns3ds/hns3ds.pak`.

## Making the pack on the console (hns560)

A release also ships `HnS3DS.cia` ready to install, with no game data: its
RomFS carries `hns3ds.rcb`, the recipe in a compact binary form
(`tools/recipe_to_rcb.py`: no JSON or zlib to read on the console). With no
pack on the SD card, or one that doesn't fit the release (after an update),
the game looks for the player's ROM (`/3ds/hns3ds/`, the root, `/roms/gba/`,
`/roms/`, `/gba/`), checks its SHA-1 and writes `sdmc:/3ds/hns3ds/hns3ds.pak`
with a progress screen (`3ds_port/src/3ds_rombuild_ui.c`), then starts. The
operations (`3ds_port/src/3ds_rombuild.c`: C, F, L, Z, S, I, R and patches)
stream each file to the SD card, so only the ROM (32 MiB) is held in memory.
`tools/build_hns_release.py` compiles that code for the computer it runs on
(`make -C 3ds_port build/rombuild_test.exe`) and checks its pack is
byte-identical to this builder's before it packs a release.

Privacy: the ROM is read into memory and never copied, uploaded or modified;
temporary files are removed even when a step fails.

Tests: `python -m unittest discover -s builder/tests` (synthetic data only).
