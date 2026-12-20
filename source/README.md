# Heart & Soul 3DS: source code

This folder is the port's own source code. It holds every file the port adds to, or changes in, [Pokémon Heart & Soul 2.0.6](https://github.com/PokemonHnS-Development/pokehns-expansion/tree/Release-v2.0.6) (tag `Release-v2.0.6`), laid out the same way:

- `3ds_port/`: the 3DS engine. Graphics, sound, input, the bottom screen, wireless, the data making on first start, the CIA.
- `src/`, `include/`, `data/`, `asm/`, `constants/`, `sound/`: Heart & Soul's own files with the port's changes, and the port's new ones.
- `builder/`: the PC builder, in Python and Go (`HnS3ds Builder.exe`).
- `tools/`: the release tools, including `release_audit.py`, which checks that nothing from the ROM ends up in a release.
- `HNS_3DS_PORT.md`: the developer notes.

## What is not here

No game data. The ROM, and anything made from it, is never published. Heart & Soul's own graphics, sound and maps are in [Heart & Soul's repository](https://github.com/PokemonHnS-Development/pokehns-expansion).

The port's own art is not here either. That means the painted and extended battle backgrounds, the move and title backgrounds, the widened map edges, the bottom-screen art, the Game Corner's art (Voltorb Flip, the slot machine and the roulette), the Pokédex frame and the MAP bar's icons, and the headers made from them (`src/data/ctr_*`, `3ds_port/src/3ds_bottom_art.h`, `3ds_gamecorner_art.h`, `3ds_slot_cabinet.h`, `3ds_slot_lever.h`, `3ds_slot_panel.h`, `3ds_roulette_art.h`, `3ds_dex_frame.h` and `3ds_clock_icons.h`). Neither are the art-preparation scripts that worked on those pictures. **So this source does not build as it is.** It is published so that you can read and learn from the port's code.

## Building, for reference

On top of a checkout of Heart & Soul at `Release-v2.0.6`, with this folder copied over it and devkitARM installed, in the devkitPro MSYS2 shell:

    make tools -j8
    make BUILD=hns generated -j8
    make -C 3ds_port -j8 PYTHON=python3

See `HNS_3DS_PORT.md` for the details.

## Licences

The port's code is under the MIT licence ([`../LICENSE-PORT.md`](../LICENSE-PORT.md)). Heart & Soul, pokeemerald-expansion and pokeemerald keep their own terms. Third-party code is listed in [`../THIRD_PARTY_NOTICES.md`](../THIRD_PARTY_NOTICES.md). Credits are in [`../CREDITS-3DS.md`](../CREDITS-3DS.md).
