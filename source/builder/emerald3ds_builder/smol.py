"""The expansion's "smol" compression (.smol, .smolTM), decoded in Python.

A pokeemerald-expansion ROM (Heart & Soul's) stores most graphics this way;
the builder decodes them where a generator needs the raw pixels (the intro
scene for gen_intro_margins.py). A port of src/decompress.c
(SmolDecompressData, SmolDecompressTilemap): the GBA's unrolled ARM loops are
one continuous stream of 4-bit tANS symbols here, which is what they decode.

Header (two little-endian u32):
    data:    mode:4 imageSize:14 symSize:14 | initialState:6 bitstreamSize:13 loSize:13
    tilemap: mode:4 tilemapSize:14 symSize:14 | tileNumberSize:32
"""

from __future__ import annotations

import struct

MODE_LZ77 = 0
BASE_ONLY = 1
ENCODE_SYMS = 2
ENCODE_DELTA_SYMS = 3
ENCODE_LO = 4
ENCODE_BOTH = 5
ENCODE_BOTH_DELTA_SYMS = 6
IS_TILEMAP = 8
DATA_MODES = {BASE_ONLY, ENCODE_SYMS, ENCODE_DELTA_SYMS, ENCODE_LO, ENCODE_BOTH, ENCODE_BOTH_DELTA_SYMS}
LO_ENCODED = {ENCODE_LO, ENCODE_BOTH, ENCODE_BOTH_DELTA_SYMS}
SYM_ENCODED = {ENCODE_SYMS, ENCODE_DELTA_SYMS, ENCODE_BOTH, ENCODE_BOTH_DELTA_SYMS}
SYM_DELTA = {ENCODE_DELTA_SYMS, ENCODE_BOTH_DELTA_SYMS}


class SmolError(ValueError):
    pass


def _template(j: int) -> tuple[int, int, int]:
    """sYkTemplate[j]: (k, y, mask) for a state j in 1..127."""
    k = 0
    while (j << k) < 64:
        k += 1
    return k, (j << k) - 64, (1 << k) - 1


TEMPLATE = [(0, 0, 0)] + [_template(j) for j in range(1, 128)]


def _table(words: tuple[int, int, int]) -> list[tuple[int, int, int, int]]:
    """BuildDecompressionTable: 64 entries (symbol, k, y, mask)."""
    freqs = [0] * 16
    for i, w in enumerate(words):
        for n in range(5):
            freqs[i * 5 + n] = (w >> (6 * n)) & 0x3F
        freqs[15] += (w & 0xC0000000) >> (30 - 2 * i)
    table = []
    for sym, f in enumerate(freqs):
        for j in range(f, 2 * f):
            k, y, mask = TEMPLATE[j]
            table.append((sym, k, y, mask))
    if len(table) != 64:
        raise SmolError("bad tANS frequencies (%d states)" % len(table))
    return table


class _Stream:
    """The tANS bit reader shared by the LO and symbol vectors."""

    def __init__(self, data: bytes, word: int, state: int):
        self.data = data
        self.word = word
        self.bits = self._read(word)
        self.index = 0
        self.state = state

    def _read(self, word: int) -> int:
        off = word * 4
        if off + 4 > len(self.data):
            return 0
        return struct.unpack_from("<I", self.data, off)[0]

    def nibbles(self, table, count: int, delta: bool = False, start: int = 0) -> list[int]:
        out = []
        bits, index, state, word = self.bits, self.index, self.state, self.word
        current = start
        for _ in range(count):
            sym, k, y, mask = table[state]
            state = y + ((bits >> index) & mask)
            index += k
            if index >= 32:
                word += 1
                bits = self._read(word)
                index -= 32
                if index:
                    state += (bits & ((1 << index) - 1)) << (k - index)
            if delta:
                current = (current + sym) & 0xF
                out.append(current)
            else:
                out.append(sym)
        self.bits, self.index, self.state, self.word = bits, index, state, word
        return out


def _instructions(lo: bytes, lo_size: int, syms: list[int], out_units: int) -> list[int]:
    """DecodeInstructions: the output as u16 values."""
    dest: list[int] = []
    p = 0
    s = 0
    while True:
        if lo[p] & 0x80:
            length = (lo[p] & 0x7F) | (lo[p + 1] << 7)
            offset = lo[p + 2] & 0x7F
            if lo[p + 2] & 0x80:
                offset |= lo[p + 3] << 7
                p += 4
            else:
                p += 3
        else:
            length = lo[p] & 0x7F
            offset = lo[p + 1] & 0x7F
            if lo[p + 1] & 0x80:
                offset |= lo[p + 2] << 7
                p += 3
            else:
                p += 2
        if length:
            value = syms[s]
            s += 1
            dest.append(value)
            if offset == 1:
                dest.extend([value] * length)
            else:
                start = len(dest) - offset
                if start < 0:
                    raise SmolError("copy before the start of the output")
                for n in range(length):
                    dest.append(dest[start + n])
        else:
            dest.extend(syms[s:s + offset])
            s += offset
        if p >= lo_size:
            break
        if len(dest) > out_units + 0x10000:
            raise SmolError("output overrun")
    return dest


def _u16s(raw: bytes, count: int) -> list[int]:
    return list(struct.unpack_from("<%dH" % count, raw, 0)) if count else []


def decompress(src: bytes, offset: int = 0) -> bytes:
    """Decode the smol data or tilemap that starts at src[offset]."""
    w0, w1 = struct.unpack_from("<II", src, offset)
    mode = w0 & 0xF
    body = memoryview(src)[offset + 8:]
    if mode == IS_TILEMAP:
        tilemap_size = (w0 >> 4) & 0x3FFF
        sym_size = (w0 >> 18) & 0x3FFF
        tile_number_size = w1
        lo_offset = sym_size * 2 + 2 * (sym_size % 2)
        syms = _u16s(bytes(body[:sym_size * 2]), sym_size)
        lo = bytes(body[lo_offset:lo_offset + tile_number_size + 4])
        units = tilemap_size // 2
        values = _instructions(lo, tile_number_size, syms, units)[:units]
        total = 0
        for i, v in enumerate(values):  # DeltaDecodeTileNumbers
            total = (total + v) & 0xFFFF
            values[i] = total
        return struct.pack("<%dH" % len(values), *values)
    if mode not in DATA_MODES:
        raise SmolError("not smol data (mode %d)" % mode)
    image_size = ((w0 >> 4) & 0x3FFF) * 4
    sym_size = (w0 >> 18) & 0x3FFF
    initial_state = w1 & 0x3F
    bitstream_size = (w1 >> 6) & 0x1FFF
    lo_size = (w1 >> 19) & 0x1FFF
    if lo_size == 0 or sym_size == 0:
        return bytes(image_size)
    data = bytes(body)
    units = image_size // 2
    if mode == BASE_ONLY:
        syms = _u16s(data, sym_size)
        lo = data[sym_size * 2:sym_size * 2 + lo_size]
    else:
        lo_freqs = sym_freqs = None
        words = [struct.unpack_from("<I", data, 4 * i)[0] for i in range(6)]
        if mode == ENCODE_LO:
            lo_freqs, first = words[0:3], 3
        elif mode in (ENCODE_SYMS, ENCODE_DELTA_SYMS):
            sym_freqs, first = words[0:3], 3
        else:
            lo_freqs, sym_freqs, first = words[0:3], words[3:6], 6
        stream = _Stream(data, first, initial_state)
        left = 0
        lo = syms = None
        if mode in LO_ENCODED:
            n = stream.nibbles(_table(lo_freqs), lo_size * 2)
            lo = bytes(n[i] | (n[i + 1] << 4) for i in range(0, len(n), 2))
            left += 12
        if mode in SYM_ENCODED:
            n = stream.nibbles(_table(sym_freqs), sym_size * 4, delta=mode in SYM_DELTA)
            syms = [n[i] | (n[i + 1] << 4) | (n[i + 2] << 8) | (n[i + 3] << 12) for i in range(0, len(n), 4)]
            left += 12
        left += 4 * bitstream_size
        if syms is None:
            syms = _u16s(data[left:], sym_size)
            left += sym_size * 2
        if lo is None:
            lo = data[left:left + lo_size]
    values = _instructions(lo, lo_size, syms, units)
    if len(values) < units:
        raise SmolError("short output (%d of %d halfwords)" % (len(values), units))
    return struct.pack("<%dH" % units, *values[:units])


def compressed_size_hint(src: bytes, offset: int = 0) -> int:
    """The decoded size the header names, in bytes."""
    w0, _ = struct.unpack_from("<II", src, offset)
    if w0 & 0xF == IS_TILEMAP:
        return (w0 >> 4) & 0x3FFF
    return ((w0 >> 4) & 0x3FFF) * 4
