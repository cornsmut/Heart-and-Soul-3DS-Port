package main

// hns3ds.pak (builder/emerald3ds_builder/pak.py): byte for byte what the
// Python builder writes.

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"hash/crc32"
	"os"
	"path/filepath"
	"sort"
	"strings"
)

const pakAlign = 32

var pakTypes = []struct {
	prefix string
	code   uint32
}{
	{"graphics/", 1}, {"data/", 1}, {"generated/", 1}, {"maps/", 2}, {"scripts/", 3},
	{"sound/", 4}, {"gamedata/", 5}, {"voxel/", 6},
}

func pathID(path string) uint64 {
	v := uint64(0xcbf29ce484222325)
	for _, b := range []byte(path) {
		v ^= uint64(b)
		v *= 0x100000001b3
	}
	return v
}

func entryType(path string) uint32 {
	for _, t := range pakTypes {
		if strings.HasPrefix(path, t.prefix) {
			return t.code
		}
	}
	return 0
}

// engineABI: the CRC-32 of every file's path, size and CRC, sorted by path.
func engineABI(files map[string][]byte) uint32 {
	paths := make([]string, 0, len(files))
	for p := range files {
		paths = append(paths, p)
	}
	sort.Strings(paths)
	var text bytes.Buffer
	for _, p := range paths {
		fmt.Fprintf(&text, "%s\n%d\n%08x\n", p, len(files[p]), crc32.ChecksumIEEE(files[p]))
	}
	v := crc32.ChecksumIEEE(text.Bytes())
	if v == 0 {
		v = 1
	}
	return v
}

func align(n int) int { return (n + pakAlign - 1) / pakAlign * pakAlign }

func writePak(out string, files map[string][]byte, abi uint32, romSHA1 []byte) error {
	type item struct {
		id   uint64
		path string
	}
	items := make([]item, 0, len(files))
	seen := map[uint64]string{}
	for p := range files {
		if p == "" || strings.HasPrefix(p, "/") || strings.Contains(p, "\\") || strings.Contains(p, ":") {
			return fmt.Errorf("invalid pack path %q", p)
		}
		id := pathID(p)
		if other, ok := seen[id]; ok {
			return fmt.Errorf("id collision between %s and %s", other, p)
		}
		seen[id] = p
		items = append(items, item{id, p})
	}
	sort.Slice(items, func(i, j int) bool { return items[i].id < items[j].id })
	count := len(items)
	indexOffset := 64
	dataOffset := align(indexOffset + count*40)
	index := make([]byte, count*40)
	cursor := dataOffset
	for i, it := range items {
		d := files[it.path]
		e := index[i*40:]
		binary.LittleEndian.PutUint64(e[0:], it.id)
		binary.LittleEndian.PutUint32(e[8:], entryType(it.path))
		binary.LittleEndian.PutUint32(e[12:], 0)
		binary.LittleEndian.PutUint64(e[16:], uint64(cursor))
		binary.LittleEndian.PutUint32(e[24:], uint32(len(d)))
		binary.LittleEndian.PutUint32(e[28:], uint32(len(d)))
		binary.LittleEndian.PutUint32(e[32:], crc32.ChecksumIEEE(d))
		binary.LittleEndian.PutUint32(e[36:], 0)
		cursor = align(cursor + len(d))
	}
	head := make([]byte, 64)
	copy(head, "EM3DPAK\x00")
	binary.LittleEndian.PutUint32(head[8:], 2) // schema 2 since hns638 (pak.py SCHEMA)
	binary.LittleEndian.PutUint32(head[12:], abi)
	copy(head[16:36], romSHA1)
	binary.LittleEndian.PutUint32(head[36:], uint32(count))
	binary.LittleEndian.PutUint64(head[40:], uint64(indexOffset))
	binary.LittleEndian.PutUint64(head[48:], uint64(dataOffset))
	binary.LittleEndian.PutUint32(head[56:], crc32.ChecksumIEEE(index))
	binary.LittleEndian.PutUint32(head[60:], crc32.ChecksumIEEE(head[:60]))

	if err := os.MkdirAll(filepath.Dir(out), 0o755); err != nil {
		return err
	}
	tmp := out + ".tmp"
	f, err := os.Create(tmp)
	if err != nil {
		return err
	}
	w := 0
	write := func(b []byte) error {
		n, err := f.Write(b)
		w += n
		return err
	}
	err = write(head)
	if err == nil {
		err = write(index)
	}
	if err == nil {
		err = write(make([]byte, dataOffset-w))
	}
	for _, it := range items {
		if err != nil {
			break
		}
		if err = write(files[it.path]); err == nil {
			err = write(make([]byte, (pakAlign-w%pakAlign)%pakAlign))
		}
	}
	if cerr := f.Close(); err == nil {
		err = cerr
	}
	if err != nil {
		os.Remove(tmp)
		return err
	}
	os.Remove(out)
	return os.Rename(tmp, out)
}
