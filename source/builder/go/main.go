// HnS3ds Builder: turns the player's own Pokemon Heart & Soul 2.0.6 ROM into
// the game's data pack and writes HnS3ds.cia. Nothing to install: on
// Windows, double-click it (a file dialog asks for the ROM) or drop the ROM
// on it. Command line:
//
//	"HnS3ds Builder.exe" [ROM] [-o OUTPUT.cia] [--pak OUTPUT.pak]
//
// It reads payload/ next to itself: the recipe, payload/cia/ and
// payload/tools/makerom.exe. The same recipe the Python builder reads
// (builder/emerald3ds_builder), in its zlib container.
package main

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
)

var version = "dev"

func main() {
	os.Exit(run(os.Args[1:]))
}

func run(args []string) int {
	exe, _ := os.Executable()
	base := filepath.Dir(exe)
	payload := filepath.Join(base, "payload")
	romPath, outCIA, outPak := "", "", ""
	for i := 0; i < len(args); i++ {
		switch a := args[i]; {
		case a == "-o" && i+1 < len(args):
			outCIA = args[i+1]
			i++
		case a == "--pak" && i+1 < len(args):
			outPak = args[i+1]
			i++
		case a == "--payload" && i+1 < len(args):
			payload = args[i+1]
			i++
		case a == "-h" || a == "--help" || a == "/?":
			fmt.Println(strings.TrimSpace(usage))
			return 0
		case !strings.HasPrefix(a, "-"):
			romPath = a
		}
	}
	interactive := romPath == ""
	if interactive {
		var ok bool
		romPath, ok = pickROM()
		if !ok {
			return 1
		}
	}
	if outCIA == "" && outPak == "" {
		outCIA = filepath.Join(filepath.Dir(romPath), ciaName)
	}
	progress := newProgress()
	var err error
	var r *Recipe
	if outPak != "" {
		r, err = makePack(romPath, payload, outPak, progress)
	} else {
		r, err = makeCIA(romPath, payload, outCIA, progress)
	}
	progress.finish()
	if err != nil {
		showError(err.Error())
		return 1
	}
	done := outCIA
	if outPak != "" {
		done = outPak
	}
	showInfo(fmt.Sprintf("Done (%s %s).\n\n%s\n\nCopy it to your SD card and install it with FBI.", appName, r.Release, done))
	return 0
}

const usage = `
HnS3ds Builder: makes HnS3ds.cia from your own Pokemon Heart & Soul 2.0.6 ROM
(Pokemon Emerald (USA, Europe) patched with the official pokemonHnS_v2.0.6.ups).

  "HnS3ds Builder.exe"                      a dialog asks for the ROM
  "HnS3ds Builder.exe" ROM                  HnS3ds.cia next to the ROM
  "HnS3ds Builder.exe" ROM -o OUT.cia       the CIA where you choose
  "HnS3ds Builder.exe" ROM --pak OUT.pak    only the data pack (3DSX version:
                                            sdmc:/3ds/hns3ds/hns3ds.pak)

The ROM is read on this computer only; it is not copied, uploaded or changed.
`
