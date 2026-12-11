//go:build !windows

package main

import (
	"bufio"
	"fmt"
	"os"
	"os/exec"
	"strings"
)

const isWindows = false

func hideWindow(cmd *exec.Cmd) {}

func pickROM() (string, bool) {
	fmt.Print("Path of your Pokemon Heart & Soul 2.0.6 ROM: ")
	line, err := bufio.NewReader(os.Stdin).ReadString('\n')
	line = strings.Trim(strings.TrimSpace(line), "\"")
	return line, err == nil && line != ""
}

type textProgress struct{ last string }

func newProgress() progressFn {
	p := &textProgress{}
	return p.update
}

func (p *textProgress) update(f float64, msg string) {
	if msg != p.last {
		fmt.Printf("[%3.0f%%] %s\n", f*100, msg)
		p.last = msg
	}
}

func (progressFn) finish() {}

func showError(msg string) { fmt.Fprintln(os.Stderr, "Error: "+msg) }
func showInfo(msg string)  { fmt.Println(msg) }
