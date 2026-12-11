package main

// ROM → data pack → CIA: builder/emerald3ds_builder/{rom,build,cia}.py for
// a Heart & Soul release, in Go so Windows needs nothing installed.

import (
	"crypto/sha1"
	"encoding/hex"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
)

const (
	appName     = "Heart & Soul 3DS"
	gameName    = "Pokemon Heart & Soul"
	hnsVersion  = "2.0.6"
	hnsPatch    = "pokemonHnS_v2.0.6.ups"
	hnsReleases = "https://github.com/PokemonHnS-Development/pokehns-expansion/releases"
	emeraldSHA1 = "f3ae088181bf583e55daf962a92bb46f4f1d07b7"
	emeraldName = "Pokemon Emerald (USA, Europe)"
	hnsTitle    = "POKEMON HNS"
	pakName     = "hns3ds.pak"
	ciaName     = "HnS3ds.cia"
)

// UserError: a message for the player, with what to do about it.
type UserError struct{ Message, Detail string }

func (e *UserError) Error() string {
	if e.Detail == "" {
		return e.Message
	}
	return e.Message + "\n\n" + e.Detail
}

func sha1hex(b []byte) string {
	s := sha1.Sum(b)
	return hex.EncodeToString(s[:])
}

func loadROM(path, want string) ([]byte, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, &UserError{"The ROM could not be read.", err.Error()}
	}
	if len(data) > 32*1024*1024 {
		return nil, &UserError{"This file is larger than a GBA cartridge; it is not the supported ROM.", ""}
	}
	orig := data
	for _, size := range []int{16 * 1024 * 1024, 32 * 1024 * 1024} {
		if len(orig) > size {
			continue
		}
		padded := make([]byte, size)
		copy(padded, orig)
		for i := len(orig); i < size; i++ {
			padded[i] = 0xFF
		}
		data = padded
		if sha1hex(data) == want {
			return data, nil
		}
	}
	title := ""
	if len(data) >= 0xAC {
		title = strings.TrimRight(string(data[0xA0:0xAC]), "\x00")
	}
	if sha1hex(orig) == emeraldSHA1 || sha1hex(data) == emeraldSHA1 {
		return nil, &UserError{"This is the unpatched " + emeraldName + " ROM.",
			"Patch it with the official " + hnsPatch + " (" + hnsReleases + ") first, then choose the patched file."}
	}
	if title == hnsTitle {
		return nil, &UserError{"This is a " + gameName + " ROM, but not version " + hnsVersion + ".",
			fmt.Sprintf("This release is made for Heart & Soul %s: %s patched with %s (SHA-1 %s). "+
				"Other versions and modified ROMs are not supported.", hnsVersion, emeraldName, hnsPatch, want)}
	}
	return nil, &UserError{"This file is not the supported " + gameName + " ROM.",
		fmt.Sprintf("Expected Heart & Soul %s (%s patched with %s), SHA-1 %s.", hnsVersion, emeraldName, hnsPatch, want)}
}

type progressFn func(fraction float64, message string)

// buildPack rebuilds every game-data file from the ROM and writes the pack.
func buildPack(romPath string, payload string, outPak string, progress progressFn) (*Recipe, error) {
	progress(0, "Reading the recipe")
	r, err := LoadRecipe(filepath.Join(payload, "hns3ds.recipe"))
	if err != nil {
		return nil, &UserError{"The release's recipe could not be read.", err.Error()}
	}
	progress(0.02, "Checking the ROM")
	rom, err := loadROM(romPath, r.RomSHA1)
	if err != nil {
		return nil, err
	}
	inputs := map[string][]byte{}
	for i := range r.Inputs {
		b, err := r.BuildEntry(&r.Inputs[i], rom, nil)
		if err != nil {
			return nil, &UserError{"A game data file could not be rebuilt from the ROM.", err.Error()}
		}
		inputs[r.Inputs[i].Path] = b
	}
	files := make(map[string][]byte, len(r.Entries))
	for i := range r.Entries {
		b, err := r.BuildEntry(&r.Entries[i], rom, inputs)
		if err != nil {
			return nil, &UserError{"A game data file could not be rebuilt from the ROM.", err.Error()}
		}
		files[r.Entries[i].Path] = b
		if i%500 == 0 {
			progress(0.05+0.6*float64(i)/float64(len(r.Entries)), "Extracting game data")
		}
	}
	if abi := engineABI(files); abi != r.EngineABI {
		return nil, &UserError{fmt.Sprintf("The generated data does not match this release (ABI %08x, expected %08x).",
			abi, r.EngineABI), ""}
	}
	progress(0.7, "Writing the data pack")
	sum := sha1.Sum(rom)
	if err := writePak(outPak, files, r.EngineABI, sum[:]); err != nil {
		return nil, &UserError{"The data pack could not be written.", err.Error()}
	}
	return r, nil
}

func copyFile(src, dst string) error {
	in, err := os.Open(src)
	if err != nil {
		return err
	}
	defer in.Close()
	out, err := os.Create(dst)
	if err != nil {
		return err
	}
	if _, err := io.Copy(out, in); err != nil {
		out.Close()
		return err
	}
	return out.Close()
}

func copyTree(src, dst string) error {
	return filepath.Walk(src, func(p string, info os.FileInfo, err error) error {
		if err != nil {
			return err
		}
		rel, _ := filepath.Rel(src, p)
		target := filepath.Join(dst, rel)
		if info.IsDir() {
			return os.MkdirAll(target, 0o755)
		}
		return copyFile(p, target)
	})
}

func findMakerom(payload string) (string, error) {
	name := "makerom"
	if isWindows {
		name = "makerom.exe"
	}
	p := filepath.Join(payload, "tools", name)
	if _, err := os.Stat(p); err == nil {
		return p, nil
	}
	if p, err := exec.LookPath("makerom"); err == nil {
		return p, nil
	}
	return "", &UserError{"makerom was not found, so the CIA cannot be made.",
		"It comes with the release in payload\\tools\\makerom.exe; extract the whole ZIP again."}
}

// buildCIA writes outCIA from payload/cia/ and the data pack.
func buildCIA(payload, pak, outCIA string, progress progressFn) error {
	ciaDir := filepath.Join(payload, "cia")
	names := []string{"HnS3ds.elf", "HnS3ds.smdh", "banner.bnr", "hns3ds.rsf"}
	for _, n := range append(names, "romfs") {
		if _, err := os.Stat(filepath.Join(ciaDir, n)); err != nil {
			return &UserError{"This release cannot make a CIA (" + n + " missing).",
				"Extract the whole ZIP again and run the builder from there."}
		}
	}
	makerom, err := findMakerom(payload)
	if err != nil {
		return err
	}
	work, err := os.MkdirTemp("", "hns3ds-cia-")
	if err != nil {
		return err
	}
	defer os.RemoveAll(work)
	progress(0.75, "Preparing the CIA")
	if err := copyTree(filepath.Join(ciaDir, "romfs"), filepath.Join(work, "romfs")); err != nil {
		return err
	}
	if err := copyFile(pak, filepath.Join(work, "romfs", pakName)); err != nil {
		return err
	}
	for _, n := range names {
		if err := copyFile(filepath.Join(ciaDir, n), filepath.Join(work, n)); err != nil {
			return err
		}
	}
	version := "0"
	if v, err := os.ReadFile(filepath.Join(ciaDir, "version.txt")); err == nil {
		version = strings.TrimSpace(string(v))
	}
	progress(0.8, "Writing the CIA (makerom)")
	tmp := filepath.Join(work, "out.cia")
	cmd := exec.Command(makerom, "-f", "cia", "-o", tmp, "-target", "t", "-exefslogo",
		"-rsf", "hns3ds.rsf", "-elf", names[0], "-banner", "banner.bnr", "-icon", names[1], "-ver", version)
	cmd.Dir = work
	hideWindow(cmd)
	outText, err := cmd.CombinedOutput()
	if _, serr := os.Stat(tmp); err != nil || serr != nil {
		detail := strings.TrimSpace(string(outText))
		if len(detail) > 800 {
			detail = detail[len(detail)-800:]
		}
		if err != nil {
			detail = err.Error() + "\n" + detail
		}
		return &UserError{"makerom could not write the CIA.", detail}
	}
	progress(0.95, "Saving the CIA")
	part := outCIA + ".partial"
	if err := copyFile(tmp, part); err != nil {
		return &UserError{"The CIA could not be saved.", err.Error()}
	}
	os.Remove(outCIA)
	return os.Rename(part, outCIA)
}

// makeCIA: the whole build, ROM to CIA.
func makeCIA(romPath, payload, outCIA string, progress progressFn) (*Recipe, error) {
	work, err := os.MkdirTemp("", "hns3ds-")
	if err != nil {
		return nil, err
	}
	defer os.RemoveAll(work)
	pak := filepath.Join(work, pakName)
	r, err := buildPack(romPath, payload, pak, progress)
	if err != nil {
		return nil, err
	}
	if err := buildCIA(payload, pak, outCIA, progress); err != nil {
		return nil, err
	}
	progress(1, "Done")
	return r, nil
}

// makePack: the data pack alone (for the Homebrew Launcher version).
func makePack(romPath, payload, outPak string, progress progressFn) (*Recipe, error) {
	r, err := buildPack(romPath, payload, outPak, progress)
	if err == nil {
		progress(1, "Done")
	}
	return r, err
}
