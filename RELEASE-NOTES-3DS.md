# Heart & Soul 3DS 0.8.1

An update to Heart & Soul 3DS, the unofficial native Nintendo 3DS port of Pokémon Heart & Soul 2.0.6 that uses both screens. The Game Corner is new in HD on both screens, with a new MAP bar, a Pokédex frame after a catch and fixes.

> [!IMPORTANT]
> This download **does not contain the game**. Install the CIA and put **your own** Pokémon Heart & Soul 2.0.6 ROM on the SD card (Pokémon Emerald (USA, Europe) patched with the official `pokemonHnS_v2.0.6.ups`). The game makes its data from your ROM on the first start.

## Download

Attached below:

| File | What it is | SHA-256 |
|---|---|---|
| `HnS3ds.cia` | the game, to install with FBI | `e57026abd508df54d997462b50bfdca8e49a2d82422107d4f7c4dbb779759236` |
| `HnS3ds.3dsx` | the same game for the Homebrew Launcher | `5a46fe6ceb82f0e3c184d5d69ce2c9c0851c793e805703dc8000cb329e39bbb8` |
| `HnS3ds.smdh` | the `.3dsx`'s icon and title, for older Homebrew Launchers | `b7bb506a868956f81102862dbd9bd469399d8f3878482b18729ad87399f0b274` |
| `HnS3ds-Builder.zip` | optional: `HnS3ds Builder.exe` for Windows, which makes a CIA with the game's data already inside from your ROM (see below) | `3430ecc0f1f0e3689cb167aa4b4e94f250af3405c6fcebe5930cba2fa37fff53` |

The credits and licences are in this repository. The full list of changes is in [`CHANGELOG-3DS.md`](CHANGELOG-3DS.md).

**Windows builder (optional):** extract `HnS3ds-Builder.zip`, then drag your ROM onto `HnS3ds Builder.exe` (or double-click it and choose the ROM). It writes `HnS3ds.cia` next to the ROM with the game's data already inside, so the first start has nothing to make and the ROM doesn't need to be on the SD card. That CIA is about 56 MB and is made from your ROM, so keep it to yourself. Windows may warn about an unknown publisher the first time: choose "More info", then "Run anyway".

**Updating from 0.8.0:** install the new `HnS3ds.cia` over the old one, with the ROM still on the SD card. The first start makes the game's data again, then your save carries on.

## How to install

1. Download `HnS3ds.cia` and copy it to your SD card.
2. Put your [Heart and Soul ROM](https://github.com/PokemonHnS-Development/pokehns-expansion/releases) (the `.gba` file, any name) on the root of the SD card.
3. Install `HnS3ds.cia` with FBI (custom firmware needed) and start the game from the HOME Menu.
4. The first start makes the game's data from the ROM, with a progress bar, then starts the game. This happens once per release.

The ROM is only read, never changed or sent anywhere. To update, install the new CIA over the old one with the ROM still on the card. Your save is kept.

## What's new in 0.8.1

- **Game Corner in HD, on both screens.**
  - **Voltorb Flip:** a new pixel-art board, with your coins on the bottom screen. The bottom screen is a notepad for writing notes with the stylus, with memo buttons (Voltorb, 1, 2, 3), an eraser and CLEAR.
  - **Slot machine:** the game inside a new cabinet on the top screen, with a lever that pulls as the reels start and flashing marquee bulbs. The bottom screen is a control panel; PAYOUTS is on SELECT.
  - **Roulette:** the top screen laid out like the GBA's, with a new painted wheel, a rolling silver ball that drops onto the rim, and the credit box and ball counter in the top corners. The bottom screen is a touch betting grid; its corner shows what your bet pays, and the game's messages pop up over it.
  - Going in and out of all three, both screens fade out and in together.
- **Pokédex frame after a catch:** while the caught Pokémon's Pokédex page is on the bottom screen, the top screen shows a pixel-art Pokédex with the Pokémon in Game Boy greens.
- **A new MAP bar** across the bottom screen: a weather or time-of-day icon, the game's word for the time of day, and the time in 12-hour time with the clock speed.
- **The C-stick works as a second D-pad** (New 3DS, or a Circle Pad Pro).
- **The first start can read the ROM from a .zip**, and finds the right one among other ROM zips in the same folder.
- **A new HOME Menu banner.**
- **Emulators (Azahar, Manic EMU, Android handhelds):** VIVID COLORS in ENHANCEMENTS for dull screens; the bottom screen drawn by the graphics chip so it stays sharp when scaled up; the first start works in Manic EMU on iPhone.
- **Fixed:** the stolen starter's Poké Ball no longer stays on the table in Elm's lab; no black flash backing out of a menu in fog, rain or shade; the Fly map and Pokégear bottom screen in Azahar; the name bar flickering under the Fly map; thin dark lines at the edges of the battle background in buildings, in emulators above 1x; the slot machine and roulette running slowly on an Old 3DS; the Pokémon Center staying on the top screen in the PC's Deposit Item; registered-item messages say Y, not SELECT; a character added to a scene off screen now appears when the scene ends; Azalea Town's west edge; field colours at some times of day.

## Tested on

- **Old 3DS XL, a build just before this one (hns940; this release is hns944, which adds the Fly map name bar and battle background line fixes):** the slot machine, the roulette and Voltorb Flip, each entered and left several times: about 55 to 60 frames a second in the slot machine and the roulette, and every way in and out faded cleanly.
- **Azahar:** the Game Corner while it was being made.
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

Pokémon Heart & Soul by LIL DILL and the Heart & Soul team. Pokémon Emerald 3DS by Zallax and the Emerald 3DS team. Emerald 3DS on pokeemerald-expansion by jmurth1234. Built on RHH's pokeemerald-expansion 1.15.2 and pret's pokeemerald. Ported to 3DS by Cornsmut, with help from AI (Anthropic's Claude). The painted battle backgrounds were extended by Cornsmut with Midjourney, an AI image generator, and the Game Corner's HD art was generated by Cornsmut with Google Gemini. The full list is in `CREDITS-3DS.md`, and the licences are in `LICENSE-PORT.md` and `THIRD_PARTY_NOTICES.md`.

Non-commercial fan project, not affiliated with or endorsed by Nintendo, Game Freak, Creatures or The Pokémon Company.
