# Third-party notices

What a Heart & Soul 3DS release contains besides its own work, and the terms
each comes with.

## Emerald 3DS port code (MIT)

The 3DS engine, the builder and the release tools: Copyright (c) 2026 Zallax
and Emerald 3DS contributors. Full licence and scope: `LICENSE-PORT.md`.
Heart & Soul 3DS's own additions to that code are released under the same
terms.

## pokeemerald-multiplatform (MIT)

The voxel overworld code in the game (`3ds_port/src/voxel/`) is derived from
the voxel renderer of gradenGnostic/pokeemerald-multiplatform
(https://github.com/gradenGnostic/pokeemerald-multiplatform, commit
db1cab3d2dc9f0e0a9f4a3d67983e5acf30a9a46):

    MIT License

    Copyright (c) 2026 pokeemerald-multiplatform contributors

    Permission is hereby granted, free of charge, to any person obtaining a
    copy of this software and associated documentation files (the "Software"),
    to deal in the Software without restriction, including without limitation
    the rights to use, copy, modify, merge, publish, distribute, sublicense,
    and/or sell copies of the Software, and to permit persons to whom the
    Software is furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in
    all copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
    THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
    FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
    DEALINGS IN THE SOFTWARE.

## devkitARM's 3dsx.ld (Mozilla Public License 2.0)

The game is linked with a modified copy of devkitARM's `3dsx.ld`. As the MPL
asks, its source form is included: `emerald3ds.ld.in` in this folder, under
the Mozilla Public License 2.0, https://mozilla.org/MPL/2.0/.

## libctru, citro2d, citro3d (zlib licence)

By devkitPro and contributors, linked into the game:
https://github.com/devkitPro/libctru, https://github.com/devkitPro/citro2d,
https://github.com/devkitPro/citro3d. zlib licence: this software is provided
'as-is', without any express or implied warranty; altered versions must be
plainly marked as such.

## newlib and compiler runtime

The game links newlib (https://sourceware.org/newlib/, BSD-style licences,
COPYING.NEWLIB) and LLVM's compiler-rt builtins (Apache 2.0 with LLVM
exceptions).

## Game content

Pokémon, Pokémon Emerald and their content are © Nintendo, Game Freak and
Creatures; Pokémon Heart & Soul's content belongs to its team. None of it is
in this release: the game makes its data from the player's own ROM, on the
player's console.
