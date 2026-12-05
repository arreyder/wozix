package main

import (
	"bytes"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"

	"apple2-lab/internal/emu"
	"apple2-lab/internal/prodos"
)

// Opened file descriptors >=3 use the SDK's binary write path. Include NUL,
// high-bit, trailing space and LF so normalization or truncation cannot pass.
var fileStdioPayload = []byte{0x41, 0x00, 0xff, 0x20, 0x0a}

var fileStdioLines = []string{
	`#include <stdio.h>`,
	`int main(void){`,
	`static const unsigned char b[]={65,0,255,32,10};`,
	`FILE *f=fopen("/tmp/fo","wb");int w,c;if(!f)return 2;`,
	`w=fwrite(b,1,sizeof b,f)!=sizeof b;`,
	`c=fclose(f);return w?3:(c?4:0);}`,
}

// Keep each interactive line below the 128-byte console input buffer.
func fileStdioSetupCommands() []string {
	var commands []string
	for i, line := range fileStdioLines {
		redirect := ">"
		if i != 0 {
			redirect = ">>"
		}
		commands = append(commands, "printf '%s\\n' '"+line+"' "+redirect+"/tmp/f.c")
	}
	return append(commands,
		"printf 'cc --compiler=llvm-mos -O2 --window=8 /tmp/f.c -o /tmp/f >/tmp/lf; echo $? >/tmp/fc\\n' >/tmp/d.sh",
		"printf '/tmp/f; echo $? >/tmp/fr\\n' >>/tmp/d.sh")
}

// fileStdioVerdict consumes raw payload bytes; only the separately recorded
// shell status uses maux text decoding and decimal parsing.
func fileStdioVerdict(payload []byte, payloadOK bool, status []byte, statusOK bool) []string {
	var bad []string
	if !payloadOK {
		bad = append(bad, "missing TMP/FO")
	} else if !bytes.Equal(payload, fileStdioPayload) {
		bad = append(bad, fmt.Sprintf("TMP/FO bytes %x, want %x", payload, fileStdioPayload))
	}
	if !statusOK {
		return append(bad, "missing TMP/FR")
	}
	text, _ := mauxText(status)
	n, err := strconv.Atoi(strings.TrimSpace(text))
	if err != nil || n != 0 {
		bad = append(bad, fmt.Sprintf("TMP/FR invalid or nonzero: %q", text))
	}
	return bad
}

func checkFileStdio(r *emu.Result) []string {
	bad := checkDevE2E(r)
	data, err := os.ReadFile(filepath.Join(r.OutDir, "disk.hdv"))
	if err != nil {
		return append(bad, err.Error())
	}
	disk := &prodos.Image{Data: data}
	files, err := disk.Walk()
	if err != nil {
		return append(bad, err.Error())
	}
	var payload, status, source, compileStatus []byte
	var payloadOK, statusOK, sourceOK, compileStatusOK bool
	for _, f := range files {
		switch strings.ToUpper(f.Path) {
		case "TMP/FO":
			payload, err = disk.ReadFile(f)
			payloadOK = err == nil
		case "TMP/FR":
			status, err = disk.ReadFile(f)
			statusOK = err == nil
		case "TMP/F.C":
			source, err = disk.ReadFile(f)
			sourceOK = err == nil
		case "TMP/FC":
			compileStatus, err = disk.ReadFile(f)
			compileStatusOK = err == nil
		}
	}
	if text, _ := mauxText(source); !sourceOK || text != strings.Join(fileStdioLines, "\n")+"\n" {
		bad = append(bad, "TMP/F.C missing or incomplete")
	}
	compileText, _ := mauxText(compileStatus)
	compileCode, compileErr := strconv.Atoi(strings.TrimSpace(compileText))
	if !compileStatusOK || compileErr != nil || compileCode != 0 {
		bad = append(bad, fmt.Sprintf("TMP/FC missing, invalid or nonzero: %q", compileText))
	}
	return append(bad, fileStdioVerdict(payload, payloadOK, status, statusOK)...)
}

// Opt-in only: derive from the existing workstation case without changing it.
func fileStdioCase() emuCase {
	for _, c := range emuCases {
		if c.Name != "maux-dev-e2e" {
			continue
		}
		const run = "msh /tmp/d.sh\r{w:18500}"
		const first = "printf 'cc --compiler=cc65 -O2 --window=8 /tmp/h.c -o /tmp/h1 >/tmp/l1 && /tmp/h1 >/tmp/o1\\n' >/tmp/d.sh"
		const appendFirst = "printf 'cc --compiler=cc65 -O2 --window=8 /tmp/h.c -o /tmp/h1 >/tmp/l1 && /tmp/h1 >/tmp/o1\\n' >>/tmp/d.sh"
		if !strings.Contains(c.Keys, run) || !strings.Contains(c.Keys, first) {
			panic("maux-dev-e2e-file-stdio: base keys changed")
		}
		v := c
		v.Name = "maux-dev-e2e-file-stdio"
		v.Frames += 24000
		// 69,000 frames is 1,150 seconds; 1,500 also leaves room for
		// key typing and post-capture frames beyond that minimum.
		v.Seconds = 1500
		// At 4x throttle 1500 emulated seconds need at least 375 wall
		// seconds; allow 600 including startup and host-side overhead.
		v.WallSeconds = 600
		// Allow 300 additional emulated seconds for the larger file-stdio
		// transfer before typing the original editor continuation.
		setup := strings.Join(fileStdioSetupCommands(), "\r{w:60}") + "\r{w:60}"
		v.Keys = strings.Replace(c.Keys, first, setup+appendFirst, 1)
		v.Keys = strings.Replace(v.Keys, run, "msh /tmp/d.sh\r{w:42500}", 1)
		v.Post = checkFileStdio
		return v
	}
	panic("maux-dev-e2e-file-stdio: base case missing")
}

// Registered in the default gate on adoption (A2-076): the focused
// file-stdio run is a required full-gate case. The keys guard inside
// fileStdioCase panics at startup if the base case drifts.
func init() {
	emuCases = append(emuCases, fileStdioCase())
}
