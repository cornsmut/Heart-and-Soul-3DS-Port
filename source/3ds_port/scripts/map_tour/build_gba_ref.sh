#!/bin/bash
# The GBA reference ROM of this branch, with the map tour (src/map_tour.c).
# The branch's GBA build is kept only for this: the port-only sources are left
# out, sound is not played (the 3DS's mix buffer is cut to nothing), and
# warnings are not errors. Needs a GCC for arm-none-eabi (devkitARM, or the
# xPack build): ARMGCC=/path/to/toolchain (its bin/ holds arm-none-eabi-gcc).
#
#   ARMGCC=... build_gba_ref.sh        -> pokehns.gba, pokehns.elf at the root
set -e
cd "$(dirname "$0")/../../.."
: "${ARMGCC:?set ARMGCC to the toolchain (the folder holding bin/arm-none-eabi-gcc)}"
WORK=$(mktemp -d)
CC1=$("$ARMGCC/bin/arm-none-eabi-gcc" --print-prog-name=cc1)
printf '#!/bin/sh\nexec "%s" "$@" -Wno-error\n' "$CC1" > "$WORK/cc1"
printf '#!/bin/sh\nexec "%s" -DPCM_DMA_BUF_SIZE=16 -DMAP_TOUR "$@"\n' "$ARMGCC/bin/arm-none-eabi-cpp" > "$WORK/cpp"
chmod +x "$WORK/cc1" "$WORK/cpp"
SRCS=$(ls src/*.c src/*/*.c src/*/*/*.c 2>/dev/null | grep -v '\.inc\.c$' | grep -v '^src/platform/' \
       | grep -v -E '^src/(stub|sound_mixer)\.c$' | tr '\n' ' ')
ASMS=$(ls src/*.s src/*/*.s 2>/dev/null | grep -v '^src/m4a_1\.s$' | tr '\n' ' ')
# The GBA objects only: their flags differ from any earlier GBA build's.
find build/hns/src -name '*.o' -delete 2>/dev/null || true
make BUILD=hns -j"${JOBS:-8}" rom DEVKITARM="$ARMGCC" CC1="$WORK/cc1 -quiet" CPP="$WORK/cpp" \
     C_SRCS="$SRCS" C_ASM_SRCS="$ASMS"
rm -rf "$WORK"
