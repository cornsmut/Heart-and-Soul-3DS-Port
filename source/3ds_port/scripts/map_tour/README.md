# Map tour: every map, GBA vs 3DS

The same tour (src/map_tour.c) runs in the GBA build and in the 3DS build:
a new game's data (never saved), noon, no weather, no map name pop-up, no
trainer battles, the player on each map's first warp, and a picture once the
field has been up for 40 frames. The 557 maps are Heart & Soul's own
(`map_tour_list.tsv`, made by `gen_map_tour_list.py`; link rooms left out).

## GBA pictures (here)

    ARMGCC=/path/to/arm-gcc scripts/map_tour/build_gba_ref.sh
    run_gba_tour.py pokehns.gba pokehns.elf tools/mgba/mgba-rom-test gba_tour.txt
    render_gba.py gba_tour.txt gba/

`run_gba_tour.py` runs the ROM in the repo's headless mGBA, which logs each
picture's registers, palette, OAM and VRAM; a map that resets or hangs the
game is noted and the tour goes on past it. `render_gba.py` draws them.

## 3DS pictures (Azahar or a console)

1. Put `sdmc:/3ds/hns3ds/tour.txt` on the card holding the line `tour=1` (optional lines:
   `start=N`, `end=N`). Keep the 3D slider off.
2. Start the game: it goes straight into the tour (no intro, no save is read
   or written) and saves `sdmc:/3ds/hns3ds/tour/NNNN.png` with `index.tsv`.
   If it stops or crashes, start it again: it goes on from where it was.
3. When `index.tsv` ends with DONE, set `tour=0` (or delete `tour.txt`) and send the `tour/` folder.

## Comparing

    compare.py gba/ 3ds_tour/ scripts/map_tour/map_tour_list.tsv report/

lists every map, worst first (`results.tsv`), with a picture of each that
differs: GBA, 3DS, the differences in red, and the whole 3DS screen.

## The fix check (battles)

`tour.txt` for one unattended run of a battle's moves and every battle
background (`src/map_tour.c`, TourCheck):

    tour=1
    only=23
    battle=25
    check=1
    moves=213,184,296,201,114,94,87

A wild battle in battle environment `battle=` (Totodile burned, Lapras
poisoned, both level 100 and never fainting; the foe only splashes). Each
turn uses the next of `moves=`, and a picture is taken every 10 frames
(`tour/3000.png` on; the index line's last two fields are the move and the
turn). Then every battle background at morning, day and night,
`6000 + 3 * environment + {0, 1, 2}`. The run ends with DONE in `index.tsv`.

    check_sheets.py tour/ sheets/

makes a contact sheet a move and sheets of the backgrounds.

## Looking at the painted backgrounds by hand (`view=1`)

    tour=1
    only=23
    battle=0
    view=1
    shots=0

The battle starts with no moves; about 10 seconds after the menu shows, the
14 painted backgrounds are held on screen one at a time: D-pad right/left
the next/previous picture, A the caught screen and back (the battle's menus
ignore those keys). Order: Tall Grass, Long Grass, Sand, Water, Pond, Rock
(Mountain), Rock Snow, Mountain Snow, each at morning, day and night; then
Cave, Gray Cave, Cave Water, Gray Cave Water, Volcano, Snow Cave (one
picture each): 30 in all, wrapping round. Each step is logged as `VIEW` in
`tour/index.tsv` (picture, environment, hour). Every start is a new run.
Set `tour=0` to play normally.

`transition=N` (with `battle=`) opens the battle with battle transition N
(`include/battle_transition.h`; 0 is Blur) instead of the map's own, and
pictures its first 240 frames every 3 frames (`tour/7000.png` on):

    tour=1
    only=23
    battle=0
    transition=0

## The scene tour (every scene, 3DS only)

`tour.txt` with `tour=1`, `scenes=1`, `start=` and `end=` (scene indexes,
end not included) plays each scene in `scene_tour_list.tsv`: the tour warps
to the scene's map with its variable set and its cast shown or hidden, then
starts it (stepping on the trigger tile, the map's frame script, or talking
to the person). A is pressed every 30 frames while a script or battle runs;
the party is a level 100 Mewtwo with Psychic so battles end quickly. While
the field shows, a picture goes into a 6×5 contact sheet whenever someone
moves and every 3 seconds; each scene writes `tour/scene_NNN_a.png` (and
`_b` when it needs a second sheet). A scene ends after 1.5 seconds with
nothing running; one that runs past 90 seconds soft-resets and the tour
carries on from the next (index.tsv).

Regenerate the list after scene_audit.py:

    gen_scene_tour.py /tmp/audit/findings.json

The scenes scene_audit.py flags come first (0–104 at the time of writing).

A challenge (kind 3) is begun at its attendant and played as a player
would: the tour's team is Alakazam, Lucario, Gengar and Garchomp at level
50, each with a first move no type is immune to (A takes the first move
the game allows that turn), and in battle the next Pokemon standing is sent
in. The Trainer Hill is climbed by the shortest way to each floor's stairs
(ledges, slides, walkways and the 4F's slippery floor counted), its
trainers spot the player and are fought, the roof's owner is talked to and
the elevator taken down; there the player's side is kept above half HP and
the foes at 1 HP, so the four floors fit in the challenge's 25 minutes
(a run takes about 12). Its tour.txt:

    tour=1
    scenes=1
    start=433
    end=434

## Scene tour runs for the screen rule (`sheets=0`)

    tour=1
    scenes=1
    sheets=0
    start=N
    end=M

`sheets=0` leaves the scene tour's contact sheets (`tour/scene_NNN_a.png`)
unwritten: `screen_rule.py` reads only `port.log`, and a PNG write on
Azahar's SD folder can stall for seconds to minutes while the PC reads that
folder (scenes 235, 427, 429, 431). `shots=0` does not do this: it skips only
the fix check's pictures (index 3000 and up). Rerun a scene with sheets to
look at it.

Known, under the tour in Azahar:
- The Battle Pike rooms (scenes 360-364) freeze while loading (the
  watchdog logs FROZEN). Stop, set `start=365` and start again; the index
  is kept.
- A start can stall right after "entering AgbMain" (black screen, the log
  stops there). Stop and start again. Seen once (hns685); cause unknown.
- The tour writes no save and no clock file (hns680): saves are kept in
  memory and logged as `save not written: map tour`.
- Someone who walks off the map on a side with no connection is logged
  with `edge 1` on the watcher's line and `gone off the map's edge`, and
  `screen_rule.py` lists it under "Left by the map's edge", not faults
  (hns686).

## Game Corner test stop (`corner=`, gamecorner branch)

Puts the player in a Game Corner with the Coin Case and coins, free to play by hand:

```
tour=1
end=1
corner=1
coins=3000
```

`corner=1` is Goldenrod's (slot machines, Voltorb Flip), `corner=2` Celadon's (slot machines, roulette); `coins=` is 3000 if left out (at most 9999). The tour takes New Bark Town's picture first, then walks the player in by the door. Like every tour run it plays a new game's data and never saves, so the player's own save and coins are untouched. With `debug.txt` on the card, `port.log` gets a `corner:` line at each game's start and end, for every Voltorb Flip card, every slot spin (bet, the three reel positions, matches, payout, coins) and every roulette bet and ball. Delete `tour.txt` to play normally again.
