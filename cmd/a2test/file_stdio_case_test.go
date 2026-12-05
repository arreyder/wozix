package main

import (
	"bytes"
	"strconv"
	"strings"
	"testing"
	"time"

	"apple2-lab/internal/emu"
)

func TestFileStdioVerdict(t *testing.T) {
	good := append([]byte(nil), fileStdioPayload...)
	cases := []struct {
		name      string
		payload   []byte
		payloadOK bool
		status    []byte
		statusOK  bool
		wantOK    bool
	}{
		{"exact", good, true, []byte("0\n"), true, true},
		{"trailing-extra-space", append(bytes.Clone(good), ' '), true, []byte("0\n"), true, false},
		{"trailing-newline-mutation", append(bytes.Clone(good[:len(good)-1]), ' '), true, []byte("0\n"), true, false},
		{"missing-payload", nil, false, []byte("0\n"), true, false},
		{"nonzero", good, true, []byte("3\n"), true, false},
		{"missing-status", good, true, nil, false, false},
		{"invalid-status", good, true, []byte("0x\n"), true, false},
		{"maux-status", good, true, []byte{'0' | 0x80, '\r' | 0x80}, true, true},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			bad := fileStdioVerdict(tc.payload, tc.payloadOK, tc.status, tc.statusOK)
			if (len(bad) == 0) != tc.wantOK {
				t.Fatalf("verdict %v, wantOK %v", bad, tc.wantOK)
			}
		})
	}
}

func TestFileStdioTimeBudget(t *testing.T) {
	c := fileStdioCase()
	if c.Frames != 69000 || c.Seconds != 1500 || c.Seconds*60 <= c.Frames || c.Speed != 4 || caseWallBudget(c) != 600*time.Second || caseWallBudget(emuCase{}) != 5*time.Minute {
		t.Fatalf("bad focused budget: frames=%d seconds=%d speed=%d wall=%s", c.Frames, c.Seconds, c.Speed, caseWallBudget(c))
	}
	for _, tc := range []struct {
		name string
		c    emuCase
		want int
	}{
		{"focused", c, 1500},
		{"existing-fixture-default", emuCase{Name: "maux-dev-e2e"}, 950},
	} {
		t.Run(tc.name, func(t *testing.T) {
			o := emu.Options{Frames: 69000, Seconds: 950}
			applyCaseTimeBudget(tc.c, &o)
			args := emu.BuildArgs(&o)
			want := strconv.Itoa(tc.want)
			for i := 0; i+1 < len(args); i++ {
				if args[i] == "-t" && args[i+1] == want {
					return
				}
			}
			t.Fatalf("missing -t %s in %v", want, args)
		})
	}
}

func TestFileStdioSetupFitsConsole(t *testing.T) {
	for _, command := range fileStdioSetupCommands() {
		if len(command) >= 120 {
			t.Fatalf("guest command exceeds conservative limit: %d bytes: %s", len(command), command)
		}
	}
}

func TestFileStdioCaseIsRegistered(t *testing.T) {
	var base, registered *emuCase
	for i := range emuCases {
		switch emuCases[i].Name {
		case "maux-dev-e2e":
			base = &emuCases[i]
		case "maux-dev-e2e-file-stdio":
			registered = &emuCases[i]
		}
	}
	focused := fileStdioCase()
	if base == nil {
		t.Fatal("missing base case")
	}
	if registered == nil {
		t.Fatal("focused case must be registered in the default gate")
	}
	if registered.Keys != focused.Keys || registered.Disk != focused.Disk || registered.Frames != focused.Frames {
		t.Fatal("registered case does not match the guarded constructor")
	}
	if strings.Contains(base.Keys, "/tmp/fo") || !strings.Contains(focused.Keys, "/tmp/fo") || focused.Disk != base.Disk || focused.TCPGW != "a2cc" {
		t.Fatal("unexpected focused-case wiring")
	}
	compile := strings.Index(focused.Keys, "cc --compiler=llvm-mos -O2 --window=8 /tmp/f.c")
	run := strings.Index(focused.Keys, "/tmp/f; echo $? >/tmp/fr")
	original := strings.Index(focused.Keys, "cc --compiler=cc65 -O2 --window=8 /tmp/h.c -o /tmp/h1")
	if compile < 0 || run <= compile || original <= run {
		t.Fatalf("wrong focused script order: compile=%d run=%d original=%d", compile, run, original)
	}
}
