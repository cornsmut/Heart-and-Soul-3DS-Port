# Heart & Soul 3DS (dual-screen port) — build notes

Unofficial native Nintendo 3DS build of Pokémon Heart & Soul v2.0.6, made by
merging the Emerald 3DS dual-screen port
(jmurth1234/pokeemerald-expansion-3Ds-dualscreen, from ZallaxDev's Emerald 3DS)
into the HnS source. The game runs on the top screen and the bottom screen is a
touch menu in place of START.

Status: playable on New and Old 3DS, with the Johto/Kanto bottom screen,
HGSS-style menus, widescreen maps and battles, dynamic weather (New 3DS only)
and local wireless trades and battles. Release candidate: 0.8.0-hns809 (hns808's game,
renumbered as the first public release).
Players install the release CIA, which makes the game's data on the console from their own ROM (see `README.md`); these notes are for
building it yourself. The voxel 3D overworld is off (VOXEL=0 by default).

The working branch is `hns-3ds`. The source up to hns639 was lost on
2026-11-27 and rebuilt from the saved build chat; at hns662 every code
difference left against the hns639 build was an intended one.

## What you need (Windows)

1. devkitPro installer (https://devkitpro.org/wiki/Getting_Started), with the
   **3DS development** group selected. Then, in the "devkitPro MSYS2" shell:

       pacman -S --needed 3ds-dev

   (libctru, citro2d, citro3d, 3dstools, picasso.)
2. A host C/C++ compiler for HnS's tools: in the same MSYS2 shell,

       pacman -S --needed mingw-w64-x86_64-gcc make git

   and put `/mingw64/bin` on PATH (`export PATH=/mingw64/bin:$PATH`).
3. Python 3.11+ with Pillow (`pip install pillow`).

## Building

From this repository's root, in the devkitPro MSYS2 shell:

    make tools -j8
    make BUILD=hns generated -j8
    make -C 3ds_port -j8 PYTHON=python3

The result is `3ds_port/emerald3ds.3dsx` (~49 MB, the game data is embedded:
a development build, never to be published). It needs
`3ds_port/art/HnS_painted_backgrounds_fade_576x176.zip`, the painted battle
backgrounds with the ROM's pictures in them; the zip is gitignored for that
reason and the build stops after linking without it. `make cia` writes the CIA;
`make release-cia` and `tools/build_hns_release.py` make the release, which
holds no game data (`builder/README.md`).
The `hns` variant is built automatically: `3ds_port/Makefile` sets
`GAME_VERSION=POKEMON_HNS` / `MAP_VERSION=hns` and passes `BUILD=hns` to every
call into the root Makefile.

## Installing

Copy a development `emerald3ds.3dsx` to `sdmc:/3ds/hns3ds/` and start it from the Homebrew
Launcher (custom firmware / Luma3DS needed). Saves go to
`sdmc:/3ds/hns3ds/hns3ds.sav` (called `emerald3ds.sav` up to hns469; renamed on first start), separate from Emerald 3DS.

For a log, create an empty `sdmc:/3ds/hns3ds/debug.txt`; the log is
`sdmc:/3ds/hns3ds/port.log`. Send that file along with any crash report.

## Files the game reads and writes in `sdmc:/3ds/hns3ds/`

| File | What |
|---|---|
| the ROM (`.gba`, any name) | read on the first start of each release |
| `hns3ds.pak` | the game's data, made from the ROM |
| `battle_bg.bin` | left by releases before hns693, when the console made the battle backgrounds; the painted ones now ship finished in the CIA |
| `hns3ds.sav` | the save |
| `emerald3ds.clock` (with `.tmp` and `.bak` while it is written) | the game clock's state, kept beside the save |
| `settings.txt` | ENHANCEMENTS and CHEATS choices |
| `debug.txt` | empty file: write `port.log`, `perf.bin` and the test-aid log lines |
| `port.log`, `port-prev.log` | the log of this start and the one before; the first start's data setup writes one even without `debug.txt` |
| `perf.bin`, `perf-prev.bin` | per-frame timings (`3ds_port/scripts/perf_report.py`) |
| `flat3d.txt` | empty file: an Old 3DS shows a battle's 3D as one picture |
| `singlebuf.txt` | empty file: the bottom screen with one buffer (two outside battles on every console since hns807; `doublebuf.txt` is no longer read) |
| `nofastbattle.txt` | empty file: an Old 3DS draws slider-down battles the older 2D way (the one-eye path is the default since hns756) |
| `nofadehold.txt` | empty file: a battle's closing fade redrawn in full each step (hns753) |
| `slidecells.txt` | empty file: the battle terrain's opening slide drawn by cells (hns751) |
| `nonbdefer.txt` | empty file: the neighbour maps' colours refitted in battles too (hns757) |
| `tour.txt` | the map and scene tour's options (`3ds_port/scripts/map_tour/README.md`) |

Developer-only switches (`scenario.txt` and `scenarios/`, `fademarks.txt`,
`ext_test.txt`, and in measurement builds `measure.txt` and `slider.txt`) are
described where they are read in `3ds_port/src/`. `boot.txt` is in the
game's RomFS, not on the SD card.

## What changed relative to the Emerald port

- Emerald-only content removed: Kanto ferry visit, Mega Stone progression,
  Hoenn per-hour encounter rules, visible-wild/always-catch/fast-egg/shiny-odds
  cheats, Mega Stone prices.
- HnS kept wherever the two disagreed (maps, flags, items, tilesets, Kanto).
- Sound: 15 mixer channels (HnS), GB-music (GBS) option routed into the 3DS
  PSG emulation, the GBS on/off argument passed through the audio wrappers.
- Flash helper functions renamed `*_Dummy` (HnS's preproc treats `DUMMY(` as
  an INCBIN macro).
- Expansion 1.17 API uses adapted to HnS's 1.15 base.
- `ChallengeSettings` aligned to 4 on 3DS (matches the GBA layout save.c pins).

## About the prebuilt HnS3DS.3dsx

The first .3dsx was built in a cloud sandbox where devkitPro's downloads were
blocked, with a toolchain assembled from source instead: clang 18 (C),
GNU as 2.41 (assembly), ld.lld (link), devkitPro's newlib + libctru + citro2d/3d
and 3dstools/picasso built from their GitHub sources. A devkitPro (GCC) build of
this tree is the reference; if the prebuilt one misbehaves, build with devkitPro
before reporting the bug.

The tree builds with both linkers: the linker script names a PT_TLS segment and
writes EXCLUDE_FILE once per section, a form GNU ld and lld both honour.

## Recent changes (hns763-hns808)

User-facing changes since the hns765 release-candidate docs; the test builds
between them (tour switches, recorders, measurements) are left out.
- hns808: FORCE WEATHER (the hns730 test switch) no longer offered;
  DYNAMIC WEATHER not offered on an Old 3DS, where it stays off and each map
  keeps its own weather. Checked on both consoles (12-10).
- hns807: two bottom-screen buffers outside battles on every console (the
  Old 3DS too); battles keep one buffer (hns627). Old 3DS XL test with
  hns802 + doublebuf.txt: no more slow frames opening menus than one buffer.
- hns802: in fog, a ripple or a jump into grass no longer turns tall grass
  pale (the field-effect palette is never fog-lightened; hns691 covered only
  the fade-in). Checked in Azahar (Violet City night and day, Route 29).
- hns797: GAME OPTIONS and GB SOUNDS on SETTINGS' first screen.
- hns796: no read past a sound wave's end at its loop (the pops in New Bark
  and Gold's house). Cries compared with a GBA recording (mGBA): the same.
- hns789: the naming screen's cursor no longer squished (a list's sprite
  sheets placed one after another again, as on the GBA).
- hns776: Hex/Venoshock on a statused foe no longer crashes.
- hns771-778: Old 3DS battle flash and text-box drawing faster.

## Known issues

See README.md's list. For developers also:
- Old 3DS XL battle speed with the slider down: 0.14-0.25% of frames missed
  (hns762), 0.18% (hns802), 0.94% over a longer session (hns808, in ~50
  short bursts during moves); what is left is large move animations (a game
  task of 8-10 ms a frame, hns764 logs it as `slow task`), the first Fight
  press, and 2-3 frames at each battle's start and end. With the slider up
  about 5% (hns802).
- `make verify`: the voxel, Kanto-ferry and Mega-progression tests fail by
  design (voxels off, Emerald content removed); evolution_animation_test's
  harness does not compile against HnS (its guard is in place).
- The ROM (GBA) build from this branch is not supported: the port changes
  shared audio structs. Use the upstream Release-v2.0.6 tag for the GBA ROM.
- Map tour in Azahar only: a start can stall right after "entering
  AgbMain" (black screen, no frame, the log stops there); stopping and
  starting again goes on. Seen once (hns685, after the Battle Pike room 360
  freeze), never on a console; cause not known. The Battle Pike rooms
  (scenes 360-364) freeze while loading under the tour; start past them
  with `start=365`.

- hns691: in fog the tall grass under a standing Pokémon or person keeps
  the ground's night colours; it was lightened to a pale cloud (Violet
  City by Sprout Tower at night, the user's report). Other field effects
  on the same palette (ripples, short and long grass, ash, hot springs
  water) are no longer lightened in fog either.
- hns690: the bottom screen's sharp scaling is on (the user's choice):
  summaries and puzzle screens draw their stretched text with crisp edges.
  It ran cleanly on a New 3DS XL with hns689's test file; the file is no
  longer read. Not yet run on an Old 3DS XL.
- hns689: the bottom screen's sharp scaling is off unless
  `sdmc:/3ds/hns3ds/sharp_scaling.txt` is on the card (a test switch): on
  hns687 it ran on a console for the first time and the New 3DS XL froze on
  a summary out of a battle. Summaries and puzzle screens use plain scaling,
  as before hns687. A render target deleted inside an open frame (a
  citro3d panic that stops the program with no log line) is now logged and
  put off to the next frame.
- hns688 (superseded, not given out): the bottom screen's sharp scaling (a magnified summary) lets its
  texture go at the start of the next frame, not inside the frame (citro3d
  stops the console when a render target is deleted inside one); and when
  another VRAM request fails, the texture is given up first and the request
  tried again. Its first success is logged (debug only). The linear-memory
  fallback is gone: Citro3D takes no render target there.
- hns687: Pokémon on the field (the extended palettes) keep the night
  tint in fog: Violet City at night in fog showed some in daylight colours
  (New 3DS XL, hns684) when a lamp's light palette sat in OBJ palette 2.
  The time blend no longer picks them by that slot, and the fog's fade-in
  blends them as it does the NPCs. The bottom screen's sharp scaling makes
  its texture in VRAM (linear memory if VRAM is short), and its memory
  probe no longer logs its own tries as failures. The log's `OW pals` line
  gives each OBJ palette slot's tag.
- hns686: map tour only: someone a scene walks off the map on a side with no
  connection (the Battle Arena's opponent) is logged as leaving by the
  map's edge, and the scene check lists it apart from faults.
- hns685: someone hidden for a walk-in that never came no longer leaves
  their object slot marked: the next object put in that slot (Giovanni's
  Murkrow in the Rocket Hideout) walked in from far off. Also hns684's
  standing-till-dark rule is taken out again, and an object added again
  under the same id first removes the old one still on its way out.
- hns684: on a map that fits the 3DS view, someone a scene sends off with no
  way out goes at once only if they are off the 3DS screen; on it they stand
  until the screen goes dark, or until the script ends (the Battle Arena's
  attendant waits for the battle's fade again, as before hns677).
- hns683: the run-off's limits are hns680's again (hns681-682 changed them
  and left Azalea Gym's trainers standing); hns681's walk-in fix stays:
  people walking into a scene count hidden objects in their way again (as
  before hns677).
- hns680: map tour only: while the tour runs, the game's saves go to memory
  only (the save file and its clock file are not written; one log line a
  save), and a scene that reaches the Battle Frontier's party screen ends
  there (TOUR MENU, then its SHOT) instead of asking round for ever.
- hns679: map tour only: scene 337 (a resumed Battle Dome challenge) starts
  in front of the singles attendant (5,11), where the game puts a player who
  saved there; its walk to the door no longer starts at the entrance.
- hns678: someone with no way out of the 3DS's view stays (until out of
  sight) only if they could ever be out of sight: judged by the cells they
  can reach, not by the map's whole layout (Elm's lab shares a layout with
  another room). settings.txt no longer has `run=` (RUN is the save's
  AUTORUN; an old line is dropped). Down from OPTION wraps to MAP when
  neither Y nor RUN is shown. Map tour: 20 frame scenes whose script walks
  the player first (Elm's lab, the department stores' elevators, Fuchsia's
  and the Safari gate's way back, Koga's room, the GS Ball outside Kurt's,
  the Dome's waiting room, Trainer Hill's elevator) now start where the game
  puts the player before that walk.
- hns677: someone a scene sends off the 3DS's wider view (the officer in
  Elm's lab, left standing after removeobject) now leaves by the nearest
  door, stairs or mat on any map when the view has no edge to reach, and is
  removed there; on a map that fits the view whole, nobody lingers. Hidden
  objects (an invisible follower on the mat) no longer block the way.
- hns676: RUN on the bottom screen is the game's own AUTORUN option: lit,
  the player runs without B, B walks, and the game's no-running places walk.
  It used to keep a setting of the port's own that nothing read.
- hns675: the bottom screen's column, once X has put the D-pad on it, wraps
  round: Up from MAP goes to OPTION, Down from the bottom row (Y, RUN) to MAP.
- hns674: the Berry Blender is shown at the GBA's size in the middle of the
  top screen, whole pixels, with its own message box (it was magnified to
  the screen's height, smoothed); each card on its bottom-screen page names
  its player. The blender's direct writes to its tilemap are announced.
- hns673: the Berry Blender has its own bottom-screen page, in the field
  menus' gold: each player's Berry with their hits (best, good, miss), the
  progress bar with the speed now and at its best, and a large BLEND
  button that presses A the moment it is touched. Up from the machine
  starting to the question of another go; BLEND is greyed while hits do
  not count.
- hns672: the same for the Safari Zone (its window with the SAFARI BALLS
  stock), the Bug-Catching Contest, the Battle Pike and the multi-partner
  room: the game's own start menu, with its info and clock windows, on the
  bottom screen. While it is open, the bottom screen's column takes no taps.
  Union Room and link keep it on the top screen.
- hns671: Old 3DS mode holds a battle's faded palettes as New 3DS mode does
  (tile look-ups made only to measure no longer counted as drawn); in the
  Bug-Catching Contest the bottom screen offers no SAVE; a Battle Pyramid
  menu tap can no longer be left waiting for the next START.
- hns670: in the Battle Pyramid, START opened the game's own start menu
  (REST, RETIRE) on the top screen. Its windows are made as before but kept
  off the top screen; the bottom screen draws the menu, with the floor's
  window, and a tap chooses an entry. The D-pad, A, B and START work as
  before.
- hns668-669: log lines and tour changes only. The read of a battle's
  background is timed in parts; the test-aid lines are written only with
  `debug.txt`; the tour's fix check (`check=1`) skips the INSTANT VICTORY
  cheat, which had ended its battle at the first turn.
- hns667: a trainer battle's opening missed frames on a New 3DS XL and the
  music had gaps. Each step of a send-out flash decoded the full-colour
  background again. The decode now goes through a lookup table
  (`sDirectLut`), with the same pixels. Held palettes (hns619) also run on a
  New 3DS; a background with a tile of palette 0 on BG3 (tall grass) is not
  held. Seen on a New 3DS XL: no missed frame in that battle.
- hns666: the `[AUDIO] mixer` log line gives underruns, drops, clipped
  samples, the song and the queue depth.
- hns665: the clock showed 00:00 after a new game on an empty save.
  `SiiRtcReset`'s port branch never unlocked the RTC. Not yet seen fixed.
- hns664: in the intro the platform's right end was cut flat on the wide
  screen. The centred screen's margins read on through the tilemap for the
  professor's speech (`CentredFill.extend`).
- hns641-663: the source rebuilt and matched to hns639. hns643 put back a
  missing `CtrVideo_SetBattleSideCaughtBase` call (the caught screen's side
  cells). hns663 was a release candidate of that state.
- hns644-660: the wide-screen scene rule. People walk in from the next map
  when that is the shorter way (hns644-645), come into existence two rows
  above the top row (hns646), stay hidden until in the GBA's view or out of
  the 3DS's (hns648, hns655-656), linger where they stopped when there is no
  way out (hns650), and treat doors and stairs underground as indoors
  (hns652). The scene watcher and `screen_rule.py` check all of it in the
  tour: 426 scenes, 0 faults on hns660.
- hns640: the painted battle backgrounds fade into the ROM's picture at its
  edges, so no line shows where they meet.
- hns639: the tour's background viewer (`view=1`); a battle's opening message
  advances by itself; a battle skipped on some starts fixed.
- hns638: the paintings in the 576 x 176 layout (battle screen and caught
  screen side by side). Only the surroundings ship; the first start draws
  the ROM's pictures into them and writes `battle_bg.bin`.
- hns636-637: battle backgrounds in full colour, every pixel its own colour,
  with day, twilight and night pictures chosen at a battle's start.
- hns632-635: more palette colours for the caves and water caves; Rock, Rock
  Snow and Sand follow the sky at twilight and night.
- hns630-631: a background extension tried and reverted.
- hns629: in both Cave Waters the opening colour (5) is kept for the
  openings themselves: the user saw the dark shading round the mouths' rims
  come out as the openings' colour, darker than the rock around it. Where
  colour 5 does not make a body (what a disc of radius 5 fits in) it becomes
  the darkest rock, colour 1 (`scripts/battle_bg_rim_rule.py`). Also
  `scripts/battle_art_converter.html`: the "Battle Art Converter" page the
  user can check a Midjourney panorama with before sending it (game colours,
  the rim rule, marks where colours change).
- hns628: Cave Water and gray Cave Water each painted whole from the user's
  panoramas (`art/caught/CaveWaterModern_panorama_source.png`,
  `GrayCaveWaterModern_panorama_source.png`), as the caves in hns625-626:
  gray Cave Water keyed by its palette (GrayCaveWaterModern), its panorama
  through the colour corrector (`scripts/prep_cavewater_panoramas.py`; the
  water's five blues added; pixels darker than mean 40 stay line black even
  inside shading), its lines #293141. Brown Cave Water imported as painted.
- hns627: the bottom screen keeps two buffers outside battles only. In a
  battle's menus a New 3DS XL showed the action menu's POKeMON button left in
  the move menu (the user's 120 fps video IMG_6181), as the Old 3DS XL did in
  hns606. CtrBottom_Commit switches at the frame's commit: one buffer while
  CtrVideo_InBattle(), two elsewhere (field menus, bag, party, Pokedex...);
  the buffer not written meanwhile is brought over whole before its next use.
  singlebuf.txt / doublebuf.txt as before (whether two are allowed at all).
- hns626: the gray caves' lines in the gray painting's own shade, #293141
  (its lines' median), not the palette's near-black #16181D: on the 3DS,
  colour 4 of the gray cave's palette is set to it after the palette loads
  (LoadBattleEnvironmentGfx). Brown caves unchanged.
- hns625: the brown and gray caves share nothing: each is the user's own
  panorama whole, the picture in the middle too (`bg_variants.WHOLE`: the
  side art covers every cell of the picture, as the caught screens' art
  already did; imported with MJ_PICTURE=1). New panoramas from the user for
  both. The gray one through the colour corrector
  (`scripts/prep_cave_panoramas.py`): dark strokes that are thin are line
  black, dark patches the cave-opening gray, lines in the cave-opening gray
  that are long and thin line black; brought to game pixels there so a line
  a quarter of a game pixel wide or more stays black. The game's own cave
  picture is still loaded (palette effects and the intro's entry use it),
  but not seen in caves.
- hns624: brown and gray caves each have their own painted art, from the
  user's two Midjourney panoramas (battle and caught screens side by side,
  544 x 176 game pixels: `art/caught/CaveModern_panorama_source.png` and
  `GrayCaveModern_panorama_source.png`). Gray caves share the cave's tiles
  and map; their art goes by the name GrayCaveModern and the generated tables
  key it by the gray palette (`scripts/bg_variants.py`), which
  LoadBattleEnvironmentGfx looks for when the environment is a gray cave.
  The gray panorama was cleaned as in hns623; both were cut into their two
  304-wide canvases (padded 4 lines at the bottom) and imported with
  import_battle_bg_full.py and import_battle_bg_caught.py
  (`scripts/prep_cave_panoramas.py`). On the caught screen the game's rock
  piles at the picture's bottom were cut flat by the join band (the
  panoramas have none there): their own rows put back and mirrored below.
- hns623: the Cave background (brown and gray caves) from the user's new
  Midjourney extension, made from the gray GBA picture with the gray cave's
  six colours: the top strip, the sides and the 32 lines under the picture
  (`art/sides/CaveModern_gray_mj_source.png`; cleaned by
  `scripts/prep_gray_mj_cave.py`, imported by import_battle_bg_full.py).
  Replaces hns622's line repair. The caught screen and Cave Water unchanged.
- hns622: the Cave background's painted top strip lost its outlines in gray
  caves. The import gave the painting's dark lines the cave mouths' dark
  (colour 5), which is nearly the outline's black (colour 4) in the brown
  palette but a middle gray in HnS's gray one, so the lines vanished there.
  In `art/strips/CaveModern_top.png` (rows 0-31) thin runs of colour 5
  are now colour 4 and gaps in a cave mouth's outline are bridged
  (`scripts/battle_bg_outline_repair.py`). Brown caves change by a shade.
  The sides, the lines under the picture, the caught screen and Cave Water
  are as they were.
- hns621: Azalea Gym showed a second Ariados standing at a web's end. Its
  six Ariados share a hide flag by column; a ride clears the flag, adds one
  and sets the flag again. The other one of the column stands 10 rows away:
  outside the GBA's spawn window (9 rows south), inside the 3DS's (10), so
  it was spawned as well and stayed. While a script runs, someone behind a
  flag that script cleared is spawned only where the GBA would have
  (`CtrSpawnHeldForScript`, event_object_movement.c; `ScrCmd_clearflag`).
  `addobject` itself is not affected. Not yet seen fixed: the scene tour
  shows the whole cast by itself, so it cannot tell.
- hns620: the caves' battle transition (clockwise wipe) left the top left
  of the field standing for a third of a second after the wipe, then cut to
  black. Its last quarter is blacked by a window whose left edge is past its
  right one, which on the GBA runs to the end of the line and starts again
  from the left; the transition's picture read it as "to the end of the line"
  only (`WindowSpan`). A transition's windows now wrap (`WindowWraps`, in
  `WindowPartition` and `Inside`); nothing else reads windows differently.
  Seen in Azahar (`transition=5`): the wipe sweeps the last quarter and ends
  black. Not yet seen on a console.