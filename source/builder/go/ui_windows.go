//go:build windows

package main

import (
	"fmt"
	"os/exec"
	"syscall"
	"unsafe"
)

const isWindows = true

var (
	comdlg32         = syscall.NewLazyDLL("comdlg32.dll")
	user32           = syscall.NewLazyDLL("user32.dll")
	getOpenFileNameW = comdlg32.NewProc("GetOpenFileNameW")
	messageBoxW      = user32.NewProc("MessageBoxW")
)

func hideWindow(cmd *exec.Cmd) {
	cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true, CreationFlags: 0x08000000} // CREATE_NO_WINDOW
}

// OPENFILENAMEW
type openFileName struct {
	structSize      uint32
	owner           uintptr
	instance        uintptr
	filter          *uint16
	customFilter    *uint16
	maxCustomFilter uint32
	filterIndex     uint32
	file            *uint16
	maxFile         uint32
	fileTitle       *uint16
	maxFileTitle    uint32
	initialDir      *uint16
	title           *uint16
	flags           uint32
	fileOffset      uint16
	fileExtension   uint16
	defExt          *uint16
	custData        uintptr
	hook            uintptr
	templateName    *uint16
	reserved        uintptr
	reserved2       uint32
	flagsEx         uint32
}

func utf16z(s string) []uint16 {
	r, _ := syscall.UTF16FromString(s)
	return r
}

func pickROM() (string, bool) {
	// "GBA ROM\0*.gba\0All files\0*.*\0\0"
	filter := append(utf16z("Pokemon Heart & Soul ROM (*.gba)"), utf16z("*.gba")...)
	filter = append(filter, utf16z("All files")...)
	filter = append(filter, utf16z("*.*")...)
	filter = append(filter, 0)
	buf := make([]uint16, 4096)
	title := utf16z("Choose your Pokemon Heart & Soul 2.0.6 ROM")
	ofn := openFileName{
		filter:  &filter[0],
		file:    &buf[0],
		maxFile: uint32(len(buf)),
		title:   &title[0],
		flags:   0x00001000 | 0x00000800 | 0x00080000, // FILEMUSTEXIST | PATHMUSTEXIST | EXPLORER
	}
	ofn.structSize = uint32(unsafe.Sizeof(ofn))
	ret, _, _ := getOpenFileNameW.Call(uintptr(unsafe.Pointer(&ofn)))
	if ret == 0 {
		return "", false
	}
	return syscall.UTF16ToString(buf), true
}

func messageBox(text string, flags uintptr) {
	t := utf16z(text)
	c := utf16z(appName + " Builder")
	messageBoxW.Call(0, uintptr(unsafe.Pointer(&t[0])), uintptr(unsafe.Pointer(&c[0])), flags)
}

type textProgress struct{ last string }

func newProgress() progressFn {
	p := &textProgress{}
	fmt.Println(appName + " Builder")
	return p.update
}

func (p *textProgress) update(f float64, msg string) {
	if msg != p.last {
		fmt.Printf("[%3.0f%%] %s\n", f*100, msg)
		p.last = msg
	}
}

func (progressFn) finish() {}

func showError(msg string) {
	fmt.Println("Error: " + msg)
	messageBox(msg, 0x10) // MB_ICONERROR
}

func showInfo(msg string) {
	fmt.Println(msg)
	messageBox(msg, 0x40) // MB_ICONINFORMATION
}
