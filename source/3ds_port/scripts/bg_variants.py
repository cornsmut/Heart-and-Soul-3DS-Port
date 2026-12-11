"""Battle backgrounds that share another's tiles and map in other colours but
have painted art of their own (hns624). The art files go by the variant's
name (art/sides/GrayCaveModern_sides.png, ...); the generated tables key them
by the variant's palette, which battle_bg.c looks for (LoadBattleEnvironmentGfx).

  name -> (the tileset whose tiles and map it uses, its palette's symbol,
           its palette file in that tileset's folder)
"""
VARIANTS = {
    'GrayCaveModern': ('CaveModern', 'gBattleEnvironmentPalette_GrayCaveModern', 'gray_cave.pal'),
    'GrayCaveWaterModern': ('CaveWaterModern', 'gBattleEnvironmentPalette_GrayCaveWaterModern', 'gray_cave.pal'),
    # hns637: a background the user painted again for a time of day - its own
    # art, chosen at the battle's start (battle_bg.c, CtrTimeArtKey), keyed by
    # a symbol of its own (ctr_battle_bg_timekeys.h).
    'RockModernTwilight': ('RockModern', 'sCtrTimeKey_RockModernTwilight', 'palette_morning.pal'),
    'RockModernNight': ('RockModern', 'sCtrTimeKey_RockModernNight', 'palette_night.pal'),
    'TallGrassModernTwilight': ('TallGrassModern', 'sCtrTimeKey_TallGrassModernTwilight', 'palette_morning.pal'),
    'TallGrassModernNight': ('TallGrassModern', 'sCtrTimeKey_TallGrassModernNight', 'palette_night.pal'),
    'LongGrassModernTwilight': ('LongGrassModern', 'sCtrTimeKey_LongGrassModernTwilight', 'palette_morning.pal'),
    'LongGrassModernNight': ('LongGrassModern', 'sCtrTimeKey_LongGrassModernNight', 'palette_night.pal'),
}
# The time-of-day ones: name -> (the background, 'twilight' or 'night').
TIME_ART = {'RockModernTwilight': ('RockModern', 'twilight'), 'RockModernNight': ('RockModern', 'night'),
            'TallGrassModernTwilight': ('TallGrassModern', 'twilight'), 'TallGrassModernNight': ('TallGrassModern', 'night'),
            'LongGrassModernTwilight': ('LongGrassModern', 'twilight'), 'LongGrassModernNight': ('LongGrassModern', 'night')}


# Painted whole: the art covers the picture too, every cell of it from the
# user's painting (hns625), not only round the game's own picture.
# hns637: every painted background in colours of its own, the whole picture
# the painting's (import_full_colour_all.py).
WHOLE = {'CaveModern', 'GrayCaveModern', 'CaveWaterModern', 'GrayCaveWaterModern', 'RockModern',
         'RockSnowModern', 'SandModern', 'PondWaterModern', 'WaterModern', 'TallGrassModern',
         'LongGrassModern', 'MountainSnowModern', 'SnowCaveModern', 'VolcanoModern',
         'RockModernTwilight', 'RockModernNight', 'TallGrassModernTwilight', 'TallGrassModernNight',
         'LongGrassModernTwilight', 'LongGrassModernNight'}


def base(name):
    """The tileset whose tiles and map the art goes with."""
    return VARIANTS[name][0] if name in VARIANTS else name


def key(name):
    """The C symbol a generated table keys this art by."""
    return VARIANTS[name][1] if name in VARIANTS else 'gBattleEnvironmentTiles_' + name


# Art in colours of its own (hns636, import_full_colour_bg.py): its index is
# palette * 16 + colour, each tile in one of CTR_ART_PALETTES palettes. Known
# by an index past the two banks' 32 anywhere in the image.
def full_colour(img):
    if not hasattr(img, '_ctr_full'):
        img._ctr_full = max(img.getdata()) >= 32
    return img._ctr_full


def tile_bank(t, img):
    """A tile's palette bank from its art indices: the art's own palette
    (index >> 4) for full-colour art; else 2, or 3 for row 3's (16-31)."""
    if full_colour(img):
        return max(t) >> 4
    return 3 if max(t) >= 16 else 2
