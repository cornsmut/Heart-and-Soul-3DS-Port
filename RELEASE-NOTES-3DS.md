# Heart & Soul 3DS 2.4.6

The first public release of Heart & Soul 3DS, an unofficial native Nintendo 3DS port of Pokémon Heart & Soul 2.0.6 that uses both screens.

> [!IMPORTANT]
> This download **does not contain the game**. Install the CIA and put **your own** Pokémon Heart & Soul 2.0.6 ROM on the SD card (Pokémon Emerald (USA, Europe) patched with the official `pokemonHnS_v2.0.6.ups`). The game makes its data from your ROM on the first start.

## Download

**`HnS3DS-v2.4.6-hns808.zip`** (attached below)
SHA-256: `7214943acb2bc67cd3f0f9738ab19c74b5f51d0ab4949fcb20059bd1ad5b9a74`

The ZIP holds `HnS3DS.cia`, `HnS3DS.3dsx` with its `.smdh` for the Homebrew Launcher, `README.txt`, `CREDITS-3DS.md` and the `LICENSES` folder. There is no PC builder: the console makes the data itself.

## How to install

1. Extract the ZIP and copy `HnS3DS.cia` to your SD card.
2. Put your ROM (the `.gba` file, any name) in `/3ds/hns3ds/` on the SD card.
3. Install `HnS3DS.cia` with FBI (custom firmware needed) and start the game from the HOME Menu.
4. The first start makes the game's data from the ROM, with a progress bar, then starts the game. This happens once per release.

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

- **Old 3DS XL, hns808 (this release):** a clean first start (the data made from the ROM), and about 17 minutes of the field, menus and battles with the 3D slider down: the ENHANCEMENTS page without the weather options, and the bottom screen's two buffers outside battles. Earlier, on hns802: another clean first start (the data made from the ROM in under a minute), a new game, battles and the field with the slider down and up, sound and Pokémon cries, the SETTINGS page with the D-pad, and speech scenes.
- **New 3DS XL, hns808 (this release):** about 15 minutes of the field, menus and battles, with DYNAMIC WEATHER offered and FORCE WEATHER gone.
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

Pokémon Heart & Soul by LIL DILL and the Heart & Soul team. Pokémon Emerald 3DS by Zallax and the Emerald 3DS team. Emerald 3DS on pokeemerald-expansion by jmurth1234. Built on RHH's pokeemerald-expansion 1.15.2 and pret's pokeemerald. Ported to 3DS by Cornsmut, with help from AI (Anthropic's Claude). The painted battle backgrounds were extended by Cornsmut with Midjourney, an AI image generator. The full list is in `CREDITS-3DS.md`, and the licences are in the ZIP's `LICENSES` folder.

Non-commercial fan project, not affiliated with or endorsed by Nintendo, Game Freak, Creatures or The Pokémon Company.
