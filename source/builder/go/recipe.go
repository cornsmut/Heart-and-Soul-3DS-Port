package main

// Recipes (builder/emerald3ds_builder/recipe.py): how to rebuild each
// game-data file from the player's ROM. The Go builder reads the zlib
// container (EM3DRCP2) a Heart & Soul release ships.

import (
	"bytes"
	"compress/zlib"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"hash/crc32"
	"io"
	"os"
)

const recipeMagicZlib = "EM3DRCP2"
const recipeMagicLzma = "EM3DRCP1"

type Entry struct {
	Path    string          `json:"path"`
	Size    int             `json:"size"`
	Crc     uint32          `json:"crc"`
	Ops     [][]json.Number `json:"-"`
	RawOps  [][]any         `json:"ops"`
	Patches [][]int         `json:"patches"`
}

type Recipe struct {
	Schema    int     `json:"schema"`
	EngineABI uint32  `json:"engine_abi"`
	RomSHA1   string  `json:"rom_sha1"`
	Release   string  `json:"release"`
	Entries   []Entry `json:"entries"`
	Bitmaps   [][]int `json:"bitmaps"`
	Generated []any   `json:"generated"`
	Inputs    []Entry `json:"inputs"`
	Literals  []byte  `json:"-"`
}

func inflate(data []byte) ([]byte, error) {
	r, err := zlib.NewReader(bytes.NewReader(data))
	if err != nil {
		return nil, err
	}
	defer r.Close()
	return io.ReadAll(r)
}

func readRecipeHeader(data []byte) ([]byte, int, error) {
	if len(data) < 12 {
		return nil, 0, errors.New("not a recipe")
	}
	if string(data[:8]) == recipeMagicLzma {
		return nil, 0, errors.New("this recipe is LZMA-packed; the Windows builder needs a release made with --container zlib")
	}
	if string(data[:8]) != recipeMagicZlib {
		return nil, 0, errors.New("not a recipe")
	}
	size := int(binary.LittleEndian.Uint32(data[8:]))
	if 12+size > len(data) {
		return nil, 0, errors.New("truncated recipe")
	}
	meta, err := inflate(data[12 : 12+size])
	return meta, size, err
}

func LoadRecipe(path string) (*Recipe, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	meta, size, err := readRecipeHeader(data)
	if err != nil {
		return nil, err
	}
	r := &Recipe{}
	dec := json.NewDecoder(bytes.NewReader(meta))
	dec.UseNumber()
	if err := dec.Decode(r); err != nil {
		return nil, fmt.Errorf("recipe: %v", err)
	}
	if r.Schema != 1 {
		return nil, fmt.Errorf("unsupported recipe schema %d", r.Schema)
	}
	if len(r.Generated) != 0 {
		return nil, errors.New("this recipe needs generator scripts, which the Windows builder does not run")
	}
	if r.Literals, err = inflate(data[12+size:]); err != nil {
		return nil, fmt.Errorf("recipe literals: %v", err)
	}
	return r, nil
}

func lz77Decompress(src []byte, offset int) ([]byte, error) {
	if offset < 0 || offset+4 > len(src) || src[offset] != 0x10 {
		return nil, fmt.Errorf("no LZ77 header at %#x", offset)
	}
	size := int(src[offset+1]) | int(src[offset+2])<<8 | int(src[offset+3])<<16
	out := make([]byte, 0, size)
	pos := offset + 4
	for len(out) < size {
		if pos >= len(src) {
			return nil, errors.New("LZ77 data runs past the ROM")
		}
		flags := src[pos]
		pos++
		for bit := 0; bit < 8 && len(out) < size; bit++ {
			if flags&(0x80>>bit) != 0 {
				if pos+1 >= len(src) {
					return nil, errors.New("LZ77 data runs past the ROM")
				}
				a, b := int(src[pos]), int(src[pos+1])
				pos += 2
				length := (a >> 4) + 3
				back := (a&0xF)<<8 | b + 1
				if back > len(out) {
					return nil, errors.New("LZ77 copy before the start")
				}
				for n := 0; n < length; n++ {
					out = append(out, out[len(out)-back])
				}
			} else {
				if pos >= len(src) {
					return nil, errors.New("LZ77 data runs past the ROM")
				}
				out = append(out, src[pos])
				pos++
			}
		}
	}
	return out[:size], nil
}

func applyBitmap(src []byte, dst []byte, bitmap []int) {
	for i, s := range bitmap {
		var bit byte
		switch {
		case s == -1:
			bit = 0
		case s == -2:
			bit = 1
		default:
			bit = (src[s>>3] >> (s & 7)) & 1
		}
		if bit != 0 {
			dst[i>>3] |= 1 << (i & 7)
		} else {
			dst[i>>3] &^= 1 << (i & 7)
		}
	}
}

func opInts(op []any) ([]int, string, error) {
	if len(op) == 0 {
		return nil, "", errors.New("empty operation")
	}
	kind, ok := op[0].(string)
	if !ok {
		return nil, "", errors.New("bad operation")
	}
	vals := make([]int, len(op)-1)
	for i, v := range op[1:] {
		n, ok := v.(json.Number)
		if !ok {
			return nil, "", errors.New("bad operation argument")
		}
		x, err := n.Int64()
		if err != nil {
			return nil, "", err
		}
		vals[i] = int(x)
	}
	return vals, kind, nil
}

func slice(buf []byte, off, length int, what string) ([]byte, error) {
	if off < 0 || length < 0 || off+length > len(buf) {
		return nil, fmt.Errorf("%s range out of bounds", what)
	}
	return buf[off : off+length], nil
}

// BuildEntry rebuilds one file and checks its size and CRC-32. inputs holds
// the recipe's inputs already built, for an "I" (intro pixel map) operation.
func (r *Recipe) BuildEntry(e *Entry, rom []byte, inputs map[string][]byte) ([]byte, error) {
	out := make([]byte, 0, e.Size)
	for _, op := range e.RawOps {
		a, kind, err := opInts(op)
		if err != nil {
			return nil, fmt.Errorf("%s: %v", e.Path, err)
		}
		switch kind {
		case "C":
			b, err := slice(rom, a[0], a[1], "ROM")
			if err != nil {
				return nil, fmt.Errorf("%s: %v", e.Path, err)
			}
			out = append(out, b...)
		case "F":
			out = append(out, bytes.Repeat([]byte{byte(a[0])}, a[1])...)
		case "L":
			b, err := slice(r.Literals, a[0], a[1], "literal")
			if err != nil {
				return nil, fmt.Errorf("%s: %v", e.Path, err)
			}
			out = append(out, b...)
		case "Z":
			b, err := lz77Decompress(rom, a[0])
			if err != nil {
				return nil, fmt.Errorf("%s: %v", e.Path, err)
			}
			out = append(out, b...)
		case "S":
			b, err := smolDecompress(rom, a[0])
			if err != nil {
				return nil, fmt.Errorf("%s: smol data at %#x: %v", e.Path, a[0], err)
			}
			out = append(out, b...)
		case "R":
			off, srcStride, dstStride, count, index := a[0], a[1], a[2], a[3], a[4]
			if index < 0 || index >= len(r.Bitmaps) {
				return nil, fmt.Errorf("%s: bad bitmap", e.Path)
			}
			for k := 0; k < count; k++ {
				src, err := slice(rom, off+k*srcStride, srcStride, "ROM")
				if err != nil {
					return nil, fmt.Errorf("%s: %v", e.Path, err)
				}
				record := make([]byte, dstStride)
				applyBitmap(src, record, r.Bitmaps[index])
				out = append(out, record...)
			}
		case "I":
			mapping, err := slice(r.Literals, a[0], a[1], "literal")
			if err != nil {
				return nil, fmt.Errorf("%s: %v", e.Path, err)
			}
			b, err := introApplyMap(mapping, inputs)
			if err != nil {
				return nil, fmt.Errorf("%s: %v", e.Path, err)
			}
			out = append(out, b...)
		default:
			return nil, fmt.Errorf("%s: unknown operation %q", e.Path, kind)
		}
	}
	for _, p := range e.Patches {
		if len(p) != 3 {
			return nil, fmt.Errorf("%s: bad patch", e.Path)
		}
		b, err := slice(r.Literals, p[1], p[2], "literal")
		if err != nil || p[0] < 0 || p[0]+p[2] > len(out) {
			return nil, fmt.Errorf("%s: bad patch", e.Path)
		}
		copy(out[p[0]:], b)
	}
	if len(out) != e.Size || crc32.ChecksumIEEE(out) != e.Crc {
		return nil, fmt.Errorf("%s does not match the expected result (size %d/%d, CRC %08x/%08x)",
			e.Path, len(out), e.Size, crc32.ChecksumIEEE(out), e.Crc)
	}
	return out, nil
}
