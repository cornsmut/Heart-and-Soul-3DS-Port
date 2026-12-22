# Heart & Soul 3DS changelog

What changed for players in each release of Heart & Soul 3DS. Newest first.

## 0.8.1 (2026-12-21)

Changes since 0.8.0 (builds hns812 to hns944).

### New

- **Game Corner in HD, on both screens.**
  - **Voltorb Flip:** new pixel-art board, with your coins on the bottom screen. The bottom screen is a notepad for writing notes with the stylus, with memo buttons (Voltorb, 1, 2, 3), an eraser and CLEAR.
  - **Slot machine:** the game inside a new cabinet on the top screen, with a lever that pulls as the reels start and flashing marquee bulbs. The bottom screen is a control panel; PAYOUTS is on SELECT.
  - **Roulette:**
    - **Top screen:** laid out like the GBA's, with a new painted wheel that turns with the game's own Pokémon icons, centre and flashes. The ball is a rolling silver ball that drops onto the rim. Shroomish and Taillow pass over the balls, and the whole wheel shakes when they land. The credit box and ball counter are in the top corners.
    - **Bottom screen:** a touch betting grid on felt in the game's own colours, with the Pokémon from the table along the top and Poké Balls on the rows. A ball covers a square once it is hit. The grid's corner shows what the selection pays, as the game's own multiplier plaque at twice its size. The game's messages pop up over the grid; the first one closes at the first press or touch.
  - **Smooth ways in and out** of all three games: both screens fade out together, stay black while the next screen loads, then fade in together, with no flash or frozen frame. YES and NO stay on screen until the fade ends. Voltorb Flip now fades the field out before its board, like the slots and the roulette.
- **Pokédex frame after a catch.** While the caught Pokémon's Pokédex page is on the bottom screen, the top screen shows a pixel-art Pokédex with the Pokémon in Game Boy greens, bobbing gently over its shadow.
- **A new MAP bar on the bottom screen**, across its whole width:
  - **Left:** an icon for the weather. On a clear day it shows the time of day instead (sunrise, sun, sunset or moon). Indoors and in caves it shows a "no signal" sign.
  - **Middle:** the game's own word for the time of day (MORNING, DAY, EVENING, NIGHT).
  - **Right:** the time, in 12-hour time with AM/PM in English, then the clock speed.
- **The C-stick works as a second D-pad** (New 3DS, or a Circle Pad Pro).
- **The first start can read the Heart & Soul ROM from a .zip.** It finds the right zip among other ROM zips in the same folder.
- **New HOME Menu banner** from the new logo.

### Emulators (Azahar, including Manic EMU and Android handhelds)

- **VIVID COLORS** in ENHANCEMENTS (OFF, LOW, MEDIUM, HIGH), for dull-looking screens. It's offered only when the game runs in an emulator.
- **The bottom screen is drawn by the graphics chip in an emulator**, so it stays sharp when the emulator scales it up. Only what changed is redrawn, which cut the stutter this caused in battles.
- **The first start works in Manic EMU on iPhone.** The progress bar no longer crashes it, and the ROM can be read from the SD card instead of all into memory.

### Fixed

- In Elm's lab, the stolen starter's Poké Ball no longer stays on the table.
- No black flash when backing out of a menu in fog, rain or shade.
- **Azahar:** the Fly map and the Pokégear showed a black bottom screen.
- **Emulators above 1x:** thin dark lines at the edges of the battle background in buildings.
- The name bar under the Fly map no longer flickers as the cursor crosses the map.
- The slot machine and the roulette ran slowly on an Old 3DS (29 fps at the roulette). Both now run at 55-60 fps.
- In the PC's Deposit Item, the Pokémon Center stays on the top screen.
- Registered-item messages say Y, not SELECT.
- A character added to a scene off screen now appears when the scene ends.
- Azalea Town's west edge is now drawn as painted.
- Field colours no longer go wrong at some times of day; the time-of-day blend is kept in range.

## 0.8.0 (2026-12-11)

The first public release. See `RELEASE-NOTES-3DS.md`.
