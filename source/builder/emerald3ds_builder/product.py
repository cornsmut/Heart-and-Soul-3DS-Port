"""What this builder builds: the names shared by the builder, the release
tools and the console (3ds_port/include/3ds_data.h must agree).

The builder's Python package keeps its Emerald 3DS name (emerald3ds_builder):
Heart & Soul 3DS grew out of that port and shares its whole pipeline.
"""

GAME = "Pokemon Heart & Soul"
APP = "Heart & Soul 3DS"
TITLE = "Heart & Soul 3DS Builder"
# File names of the release's executable, data pack and recipe.
APP_FILE = "HnS3ds"
APP_DIR = "hns3ds"                 # sdmc:/3ds/hns3ds/
PAK_NAME = "hns3ds.pak"
RECIPE_NAME = "hns3ds.recipe"
CIA_NAME = "HnS3ds.cia"
TEMP_PREFIX = "hns3ds-"

# The ROM players have: Pokemon Emerald (USA, Europe) patched with the
# official pokemonHnS_v2.0.6.ups from
# https://github.com/PokemonHnS-Development/pokehns-expansion/releases
HNS_VERSION = "2.0.6"
HNS_PATCH = "pokemonHnS_v2.0.6.ups"
HNS_RELEASES = "https://github.com/PokemonHnS-Development/pokehns-expansion/releases"
EMERALD_SHA1 = "f3ae088181bf583e55daf962a92bb46f4f1d07b7"
EMERALD_NAME = "Pokemon Emerald (USA, Europe)"
# Internal title of every Heart & Soul build (its ROM header, 0xA0).
HNS_HEADER_TITLE = "POKEMON HNS"
