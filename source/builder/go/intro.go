package main

// The intro's leaves scene and its pixel map (builder/emerald3ds_builder/
// introscene.py): integer work only, the same bytes on every computer.

import (
	"encoding/binary"
	"fmt"
)

const (
	introScene = "graphics/intro/scene_1/"
	introW     = 240
	introH     = 256
)

func introLayer(tiles, tilemap []byte) []byte {
	entries := make([]uint16, 32*32)
	for i := 0; i < len(tilemap)/2 && i < len(entries); i++ {
		entries[i] = binary.LittleEndian.Uint16(tilemap[i*2:])
	}
	out := make([]byte, introW*introH)
	for i := range out {
		out[i] = 0xFF
	}
	for r := 0; r < 32; r++ {
		for c := 0; c < 30; c++ {
			e := int(entries[r*32+c])
			base := (e & 1023) * 32
			bank := e >> 12
			for y := 0; y < 8; y++ {
				for x := 0; x < 8; x++ {
					b := 0
					if base+32 <= len(tiles) {
						b = int(tiles[base+y*4+x/2])
					}
					v := (b >> ((x & 1) * 4)) & 15
					sx, sy := x, y
					if e&0x400 != 0 {
						sx = 7 - x
					}
					if e&0x800 != 0 {
						sy = 7 - y
					}
					if v != 0 {
						out[(r*8+sy)*introW+c*8+sx] = byte(bank<<4 | v)
					}
				}
			}
		}
	}
	return out
}

func introApplyMap(mapping []byte, inputs map[string][]byte) ([]byte, error) {
	tiles, ok := inputs[introScene+"bg.4bpp"]
	if !ok {
		return nil, fmt.Errorf("the intro scene's tiles are missing")
	}
	var scene [4][]byte
	for L := 0; L < 4; L++ {
		m, ok := inputs[fmt.Sprintf("%sbg%d_map.bin", introScene, L)]
		if !ok {
			return nil, fmt.Errorf("the intro scene's map %d is missing", L)
		}
		scene[L] = introLayer(tiles, m)
	}
	out := make([]byte, 0, len(mapping)/4)
	for i := 0; i+4 <= len(mapping); i += 4 {
		w := binary.LittleEndian.Uint32(mapping[i:])
		if w&0x80000000 != 0 {
			out = append(out, byte(w))
			continue
		}
		L, y, x := int(w>>16), int(w>>8&0xFF), int(w&0xFF)
		if L > 3 || x >= introW {
			return nil, fmt.Errorf("bad pixel map")
		}
		out = append(out, scene[L][y*introW+x])
	}
	return out, nil
}
