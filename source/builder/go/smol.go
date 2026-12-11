package main

// The expansion's "smol" compression (.smol, .smolTM): a port of
// builder/emerald3ds_builder/smol.py, itself a port of src/decompress.c.

import (
	"encoding/binary"
	"errors"
	"fmt"
)

const (
	smolBaseOnly            = 1
	smolEncodeSyms          = 2
	smolEncodeDeltaSyms     = 3
	smolEncodeLo            = 4
	smolEncodeBoth          = 5
	smolEncodeBothDeltaSyms = 6
	smolIsTilemap           = 8
)

type tansEntry struct{ sym, k, y, mask uint32 }

var tansTemplate [128][3]uint32 // k, y, mask for states 1..127

func init() {
	for j := uint32(1); j < 128; j++ {
		k := uint32(0)
		for (j << k) < 64 {
			k++
		}
		tansTemplate[j] = [3]uint32{k, (j << k) - 64, (1 << k) - 1}
	}
}

func tansTable(words []uint32) ([]tansEntry, error) {
	var freqs [16]uint32
	for i, w := range words {
		for n := 0; n < 5; n++ {
			freqs[i*5+n] = (w >> (6 * n)) & 0x3F
		}
		freqs[15] += (w & 0xC0000000) >> (30 - 2*i)
	}
	var table []tansEntry
	for sym, f := range freqs {
		for j := f; j < 2*f; j++ {
			t := tansTemplate[j]
			table = append(table, tansEntry{uint32(sym), t[0], t[1], t[2]})
		}
	}
	if len(table) != 64 {
		return nil, fmt.Errorf("bad tANS frequencies (%d states)", len(table))
	}
	return table, nil
}

type tansStream struct {
	data  []byte
	word  int
	bits  uint32
	index uint32
	state uint32
}

func (s *tansStream) read(word int) uint32 {
	off := word * 4
	if off+4 > len(s.data) {
		return 0
	}
	return binary.LittleEndian.Uint32(s.data[off:])
}

func (s *tansStream) nibbles(table []tansEntry, count int, delta bool) ([]uint32, error) {
	out := make([]uint32, count)
	current := uint32(0)
	for i := 0; i < count; i++ {
		if int(s.state) >= len(table) {
			return nil, errors.New("tANS state out of range")
		}
		e := table[s.state]
		s.state = e.y + ((s.bits >> s.index) & e.mask)
		s.index += e.k
		if s.index >= 32 {
			s.word++
			s.bits = s.read(s.word)
			s.index -= 32
			if s.index != 0 {
				s.state += (s.bits & ((1 << s.index) - 1)) << (e.k - s.index)
			}
		}
		if delta {
			current = (current + e.sym) & 0xF
			out[i] = current
		} else {
			out[i] = e.sym
		}
	}
	return out, nil
}

func smolInstructions(lo []byte, loSize int, syms []uint16, units int) ([]uint16, error) {
	dest := make([]uint16, 0, units)
	p, s := 0, 0
	at := func(i int) (int, error) {
		if i >= len(lo) {
			return 0, errors.New("instruction stream overrun")
		}
		return int(lo[i]), nil
	}
	sym := func() (uint16, error) {
		if s >= len(syms) {
			return 0, errors.New("symbol stream overrun")
		}
		v := syms[s]
		s++
		return v, nil
	}
	for {
		var length, offset int
		b0, err := at(p)
		if err != nil {
			return nil, err
		}
		if b0&0x80 != 0 {
			b1, _ := at(p + 1)
			b2, err := at(p + 2)
			if err != nil {
				return nil, err
			}
			length = (b0 & 0x7F) | b1<<7
			offset = b2 & 0x7F
			if b2&0x80 != 0 {
				b3, err := at(p + 3)
				if err != nil {
					return nil, err
				}
				offset |= b3 << 7
				p += 4
			} else {
				p += 3
			}
		} else {
			b1, err := at(p + 1)
			if err != nil {
				return nil, err
			}
			length = b0 & 0x7F
			offset = b1 & 0x7F
			if b1&0x80 != 0 {
				b2, err := at(p + 2)
				if err != nil {
					return nil, err
				}
				offset |= b2 << 7
				p += 3
			} else {
				p += 2
			}
		}
		if length != 0 {
			value, err := sym()
			if err != nil {
				return nil, err
			}
			dest = append(dest, value)
			if offset == 1 {
				for n := 0; n < length; n++ {
					dest = append(dest, value)
				}
			} else {
				start := len(dest) - offset
				if start < 0 {
					return nil, errors.New("copy before the start of the output")
				}
				for n := 0; n < length; n++ {
					dest = append(dest, dest[start+n])
				}
			}
		} else {
			for n := 0; n < offset; n++ {
				v, err := sym()
				if err != nil {
					return nil, err
				}
				dest = append(dest, v)
			}
		}
		if p >= loSize {
			break
		}
		if len(dest) > units+0x10000 {
			return nil, errors.New("output overrun")
		}
	}
	return dest, nil
}

func u16s(raw []byte, count int) ([]uint16, error) {
	if len(raw) < count*2 {
		return nil, errors.New("truncated data")
	}
	out := make([]uint16, count)
	for i := range out {
		out[i] = binary.LittleEndian.Uint16(raw[i*2:])
	}
	return out, nil
}

func packU16(values []uint16) []byte {
	out := make([]byte, len(values)*2)
	for i, v := range values {
		binary.LittleEndian.PutUint16(out[i*2:], v)
	}
	return out
}

// smolDecompress decodes the smol data or tilemap that starts at src[offset].
func smolDecompress(src []byte, offset int) ([]byte, error) {
	if offset < 0 || offset+8 > len(src) {
		return nil, errors.New("offset out of range")
	}
	w0 := binary.LittleEndian.Uint32(src[offset:])
	w1 := binary.LittleEndian.Uint32(src[offset+4:])
	mode := w0 & 0xF
	body := src[offset+8:]
	if mode == smolIsTilemap {
		tilemapSize := int((w0 >> 4) & 0x3FFF)
		symSize := int((w0 >> 18) & 0x3FFF)
		tileNumberSize := int(w1)
		loOffset := symSize*2 + 2*(symSize%2)
		syms, err := u16s(body, symSize)
		if err != nil {
			return nil, err
		}
		end := loOffset + tileNumberSize + 4
		if end > len(body) {
			end = len(body)
		}
		if loOffset > len(body) {
			return nil, errors.New("truncated tilemap")
		}
		units := tilemapSize / 2
		values, err := smolInstructions(body[loOffset:end], tileNumberSize, syms, units)
		if err != nil {
			return nil, err
		}
		if len(values) > units {
			values = values[:units]
		}
		total := uint16(0)
		for i, v := range values {
			total += v
			values[i] = total
		}
		return packU16(values), nil
	}
	if mode < smolBaseOnly || mode > smolEncodeBothDeltaSyms {
		return nil, fmt.Errorf("not smol data (mode %d)", mode)
	}
	imageSize := int((w0>>4)&0x3FFF) * 4
	symSize := int((w0 >> 18) & 0x3FFF)
	initialState := w1 & 0x3F
	bitstreamSize := int((w1 >> 6) & 0x1FFF)
	loSize := int((w1 >> 19) & 0x1FFF)
	if loSize == 0 || symSize == 0 {
		return make([]byte, imageSize), nil
	}
	units := imageSize / 2
	var lo []byte
	var syms []uint16
	var err error
	if mode == smolBaseOnly {
		if syms, err = u16s(body, symSize); err != nil {
			return nil, err
		}
		if symSize*2+loSize > len(body) {
			return nil, errors.New("truncated data")
		}
		lo = body[symSize*2 : symSize*2+loSize]
	} else {
		if len(body) < 24 {
			return nil, errors.New("truncated data")
		}
		var words [6]uint32
		for i := range words {
			words[i] = binary.LittleEndian.Uint32(body[i*4:])
		}
		var loFreqs, symFreqs []uint32
		first := 3
		switch mode {
		case smolEncodeLo:
			loFreqs = words[0:3]
		case smolEncodeSyms, smolEncodeDeltaSyms:
			symFreqs = words[0:3]
		default:
			loFreqs, symFreqs, first = words[0:3], words[3:6], 6
		}
		stream := &tansStream{data: body, word: first, state: initialState}
		stream.bits = stream.read(first)
		left := 0
		if loFreqs != nil {
			table, err := tansTable(loFreqs)
			if err != nil {
				return nil, err
			}
			n, err := stream.nibbles(table, loSize*2, false)
			if err != nil {
				return nil, err
			}
			lo = make([]byte, loSize)
			for i := range lo {
				lo[i] = byte(n[2*i] | n[2*i+1]<<4)
			}
			left += 12
		}
		if symFreqs != nil {
			table, err := tansTable(symFreqs)
			if err != nil {
				return nil, err
			}
			delta := mode == smolEncodeDeltaSyms || mode == smolEncodeBothDeltaSyms
			n, err := stream.nibbles(table, symSize*4, delta)
			if err != nil {
				return nil, err
			}
			syms = make([]uint16, symSize)
			for i := range syms {
				syms[i] = uint16(n[4*i] | n[4*i+1]<<4 | n[4*i+2]<<8 | n[4*i+3]<<12)
			}
			left += 12
		}
		left += 4 * bitstreamSize
		if syms == nil {
			if left > len(body) {
				return nil, errors.New("truncated data")
			}
			if syms, err = u16s(body[left:], symSize); err != nil {
				return nil, err
			}
			left += symSize * 2
		}
		if lo == nil {
			if left+loSize > len(body) {
				return nil, errors.New("truncated data")
			}
			lo = body[left : left+loSize]
		}
	}
	values, err := smolInstructions(lo, loSize, syms, units)
	if err != nil {
		return nil, err
	}
	if len(values) < units {
		return nil, fmt.Errorf("short output (%d of %d halfwords)", len(values), units)
	}
	return packU16(values[:units]), nil
}
