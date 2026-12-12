# Heart & Soul 3DS 0.8.0

The first public release of Heart & Soul 3DS, an unofficial native Nintendo 3DS port of Pokémon Heart & Soul 2.0.6 that uses both screens.

> [!IMPORTANT]
> This download **does not contain the game**. Install the CIA and put **your own** Pokémon Heart & Soul 2.0.6 ROM on the SD card (Pokémon Emerald (USA, Europe) patched with the official `pokemonHnS_v2.0.6.ups`). The game makes its data from your ROM on the first start.

## Download

Attached below:

| File | What it is | SHA-256 |
|---|---|---|
| `HnS3ds.cia` | the game, to install with FBI | `1a73d33d22919225363d315e7e5be07e64f04a3d75a2a284243dd89aba94fe04` |
| `HnS3ds.3dsx` | the same game for the Homebrew Launcher | `926d20c5ef7f7cbf498d8637262bf2f317e60759926f96c66db6f772db6fd48e` |
| `HnS3ds.smdh` | the `.3dsx`'s icon and title, for older Homebrew Launchers | `b7bb506a868956f81102862dbd9bd469399d8f3878482b18729ad87399f0b274` |
| `HnS3ds-Builder.zip` | optional: `HnS3ds Builder.exe` for Windows, which makes a CIA with the game's data already inside from your ROM (see below) | `9d0dbe1dc2de3a4f853d57ed4b522b98fa1e5ec588b8c54881c142931a961990` |

The credits and licences are in this repository.

**Windows builder (optional):** extract `HnS3ds-Builder.zip`, then drag your ROM onto `HnS3ds Builder.exe` (or double-click it and choose the ROM). It writes `HnS3ds.cia` next to the ROM with the game's data already inside, so the first start has nothing to make and the ROM doesn't need to be on the SD card. That CIA is about 56 MB and is made from your ROM, so keep it to yourself. Windows may warn about an unknown publisher the first time: choose "More info", then "Run anyway".

## How to install

1. Get Heart & Soul 2.0.6: patch your own Pokémon Emerald (USA, Europe) ROM with the official `pokemonHnS_v2.0.6.ups` from [Heart & Soul's releases](https://github.com/PokemonHnS-Development/pokehns-expansion/releases).
2. Download `HnS3ds.cia` and copy it to your SD card.
3. Put your ROM (the `.gba` file, any name) in `/3ds/hns3ds/` on the SD card.
4. Install `HnS3ds.cia` with FBI (custom firmware needed) and start the game from the HOME Menu.
5. The first start makes the game's data from the ROM, with a progress bar, then starts the game. This happens once per release.

The ROM is only read, never changed or sent anywhere. To update, install the new CIA over the old one with the ROM still on the card. Your save is kept.

## What's in it

- The game on the top screen in widescreen. A Johto and Kanto touch screen on the bottom, in HeartGold/SoulSilver style.
- Maps and scenes reworked for the wider view. People in a scene walk in from off screen or from the next map, and leave the same way.
- Repainted widescreen battle backgrounds in full colour, with their own twilight and night versions, built around Heart & Soul's own battle pictures.
- On an Old 3DS, battles with the 3D slider down run at close to a steady 60 frames a second.
- Stereoscopic 3D on the top screen. In battle each Pokémon stands at its own depth in front of the scenery.
- Dynamic weather through the day and the seasons on New 3DS and New 2DS consoles, with snow settling in the north in winter. Weather moves carry on outside after a battle. You can switch it off in ENHANCEMENTS. Old 3DS and 2DS consoles keep each map's own weather.
- Local wireless trades and battles between two consoles.
- Battle speed on ZR/ZL.
- A HOME Menu icon and banner of its own.

## Tested on

- **Old 3DS XL, hns808 (an earlier build of 0.8.0):** a clean first start (the data made from the ROM), and about 17 minutes of the field, menus and battles with the 3D slider down: the ENHANCEMENTS page without the weather options, and the bottom screen's two buffers outside battles. Earlier, on hns802: another clean first start (the data made from the ROM in under a minute), a new game, battles and the field with the slider down and up, sound and Pokémon cries, the SETTINGS page with the D-pad, and speech scenes.
- **New 3DS XL, hns808 (an earlier build of 0.8.0):** about 15 minutes of the field, menus and battles, with DYNAMIC WEATHER offered and FORCE WEATHER gone.
- **Old and New 3DS XL together (12-10):** local wireless trades, and a single and a double link battle.
- A full playthrough has not been done yet.

## Known issues

- In a link battle, a Pokémon that changes form or copies another (Transform, Imposter) may not look the same on both consoles. Not yet tried.
- A battle pauses for a few frames as it loads, while its background is read from the SD card.
- On an Old 3DS with the slider down, a move with a large full-screen animation can still drop frames for under a second (in testing, between 1 frame in 500 and 1 in 100 over a battle), and the Fight menu can stall briefly the first time it opens.
- On an Old 3DS with the 3D slider up, battles drop more frames (about 1 in 20), mostly as a battle starts and ends and during large move animations.
- On an Old 3DS, single frames can also stall during the intro's slide.
- With no `dspfirm.cdc` on the SD card the game is silent, and the title screen says so. Dump it with DSP1.

For bug reports, attach `sdmc:/3ds/hns3ds/port.log`. The first start writes it by itself (and creates `debug.txt` if it fails, so the log stays on). For a problem later in the game, create an empty `sdmc:/3ds/hns3ds/debug.txt`, reproduce it and send the log.

## Credits

Pokémon Heart & Soul by LIL DILL and the Heart & Soul team. Pokémon Emerald 3DS by Zallax and the Emerald 3DS team. Emerald 3DS on pokeemerald-expansion by jmurth1234. Built on RHH's pokeemerald-expansion 1.15.2 and pret's pokeemerald. Ported to 3DS by Cornsmut, with help from AI (Anthropic's Claude). The painted battle backgrounds were extended by Cornsmut with Midjourney, an AI image generator. The full list is in `CREDITS-3DS.md`, and the licences are in `LICENSE-PORT.md` and `THIRD_PARTY_NOTICES.md`.

Non-commercial fan project, not affiliated with or endorsed by Nintendo, Game Freak, Creatures or The Pokémon Company.
