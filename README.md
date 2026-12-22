# Pokémon Heart & Soul 3DS

An unofficial, native Nintendo 3DS port of [Pokémon Heart & Soul](https://github.com/PokemonHnS-Development/pokehns-expansion) 2.0.6 that uses both screens. The game runs on the top screen in widescreen; the bottom screen is a Johto and Kanto touch screen in the style of HeartGold and SoulSilver, with the menu, map, bag and party a tap away.

It is built on [Pokémon Emerald 3DS](https://github.com/ZallaxDev/pokeemerald-3Ds-dualscreen) by Zallax and the Emerald 3DS team. **This is a fork of Heart & Soul, not the original game.**

> [!IMPORTANT]
> This repository and its releases **do not contain the game**. You install the CIA, put **your own** Pokémon Heart & Soul 2.0.6 ROM on the SD card, and the game makes its data from that ROM on your 3DS the first time it starts.

## Features

- **Both screens.** The game on the top screen, widened to the 3DS's 400 pixels. A touch bottom screen with the Johto and Kanto map, the party, the bag and the menu.
- **Widescreen maps, scenes and battles.** The view is wider than the GBA's, so maps and scenes were reworked to fit it: people in a scene walk in from off screen, or from the next map, and leave the same way.
- **Repainted battle backgrounds.** Each one is a wide panorama in full colour, with its own twilight and night versions, built around Heart & Soul's own battle picture. They ship finished.
- **Stereoscopic 3D** on the top screen, on Old and New 3DS alike. In battle each Pokémon stands at its own depth in front of the scenery.
- **Dynamic weather** on New 3DS and New 2DS consoles (ENHANCEMENTS, screen 2, on by default). Rain, storms, fog and snow change through the day and the seasons, following the 3DS's own date. Snow settles on grass and trees up north in winter. Rain Dance, Sunny Day, Hail and Snowscape carry on outside after a battle for a couple of minutes. Old 3DS and 2DS consoles don't have it: each map keeps its own weather.
- **Local wireless trades and battles** (single and double) between two 3DS consoles.
- **Battle speed** on ZR/ZL.
- **A HOME Menu icon and banner** of its own.
- Saves are kept on the SD card in `sdmc:/3ds/hns3ds/hns3ds.sav`. Installing an update never touches them.

## Installing

You need:
- A Nintendo 3DS or 2DS family console with custom firmware (Luma3DS), and FBI to install CIAs.
- Your own **Pokémon Heart & Soul 2.0.6** ROM. That is Pokémon Emerald (USA, Europe), SHA-1 `f3ae088181bf583e55daf962a92bb46f4f1d07b7`, patched with the official `pokemonHnS_v2.0.6.ups` from [Heart & Soul's releases](https://github.com/PokemonHnS-Development/pokehns-expansion/releases). The game only accepts that exact ROM.

Then:
1. Download `HnS3ds.cia` from this repository's [Releases](../../releases).
2. Copy `HnS3ds.cia` to the SD card. Put your [Pokémon Heart & Soul](https://github.com/PokemonHnS-Development/pokehns-expansion) 2.0.6 ROM (the `.gba` file, any name) in `/3ds/hns3ds/` on the SD card. The game also looks in the card's root, `/roms/gba/`, `/roms/` and `/gba/`.
3. Install `HnS3ds.cia` with FBI and start Heart & Soul 3DS from the HOME Menu.
4. The first start makes the game's data from your ROM and saves it as `/3ds/hns3ds/hns3ds.pak`, with a progress bar. This happens once per release. Then the game starts.

The ROM is only read, never changed or sent anywhere. You can remove it afterwards, but the next update will need it again.

**New 3DS tip:** after installing or updating with FBI, power the console off and on before the first start. A New 3DS sometimes keeps apps on the Old 3DS's 64 MB of memory until it restarts. The game runs the same either way, but with the full 124 MB the first start reads the ROM into memory and finishes sooner.

## Updating

Install the new `HnS3ds.cia` over the old one, with your ROM still on the SD card. The first start makes the new data. Your save stays where it is.

## Reporting bugs

Bug reports are welcome as issues. Please attach `sdmc:/3ds/hns3ds/port.log`. To log a normal session, create an empty `sdmc:/3ds/hns3ds/debug.txt` first.

## Source code

The port's source code is in [`source/`](source/): every file the port adds to, or changes in, Heart & Soul 2.0.6. It holds no game data and none of the port's art, so it does not build as it is; [`source/README.md`](source/README.md) says what is left out and why. Every release is audited so that nothing from the ROM ends up in it.

## Credits

- **Pokémon Heart & Soul**: LIL DILL and the Heart & Soul team. The game itself.
- **Pokémon Emerald 3DS**: Zallax and the Emerald 3DS team. The 3DS engine this port is built on.
- **Emerald 3DS on pokeemerald-expansion**: jmurth1234.
- **Ported to 3DS by**: Cornsmut.
- **Built on**: RHH's pokeemerald-expansion 1.15.2 and pret's pokeemerald.

The full chain of credits, including every Heart & Soul developer, is in [`CREDITS-3DS.md`](CREDITS-3DS.md). Heart & Soul asks that anyone using it credit Pokémon Heart & Soul and keep that whole chain. Please do the same if you build on this port.

## AI disclosure

**AI was used to create this port**: much of its code, tools and the builder were written with Anthropic's Claude (Claude Code), directed, reviewed and tested on real hardware by Cornsmut. The painted battle backgrounds were extended by Cornsmut with Midjourney, an AI image generator. The Game Corner's HD art was generated by Cornsmut with Google Gemini, another AI image generator. The widened map edges were laid out by Cornsmut from the game's own tiles. The title screen says that AI was used as well.

## Licences

- The Emerald 3DS port code is under the MIT licence ([`LICENSE-PORT.md`](LICENSE-PORT.md)).
- Everything else a release ships is covered in [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).
- Heart & Soul, pokeemerald-expansion and pokeemerald keep their own terms.

## Legal

Heart & Soul 3DS is a non-commercial fan project, not affiliated with or endorsed by Nintendo, Game Freak, Creatures or The Pokémon Company. Pokémon and Pokémon Emerald are © Nintendo, Game Freak and Creatures. Pokémon is a trademark of its respective owners. No game data is distributed here.
