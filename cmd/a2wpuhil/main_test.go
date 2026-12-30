package main

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"apple2-lab/internal/wpuhil"
)

func intp(v int) *int { return &v }

func u32p(v uint32) *uint32 { return &v }

func regWrites(prefix string, start uint32, value uint32, n int) []wpuhil.FastReplayStep {
	var out []wpuhil.FastReplayStep
	for i := 0; i < n; i++ {
		out = append(out, wpuhil.FastReplayStep{
			Name: prefix + string(rune('a'+i)), Op: "write_reg",
			Offset: intp(int(start) + i), Value: intp(int((value >> (8 * i)) & 0xff)),
		})
	}
	return out
}

func TestRunFastReplayMockCorpus(t *testing.T) {
	m := wpuhil.NewMockBackend()
	img := make([]byte, 64)
	copy(img, "WPU1-mock-image")
	steps := []wpuhil.FastReplayStep{
		{Name: "reset", Op: "reset"},
		{Name: "load-crc", Op: "load", ModuleID: u32p(wpuhil.ModuleCRC32), ImageHex: hex.EncodeToString(img)},
	}
	steps = append(steps, regWrites("crcmod", wpuhil.FastRegMod0, wpuhil.ModuleCRC32, 4)...)
	steps = append(steps, regWrites("crclen", wpuhil.FastRegLenLo, 9, 2)...)
	steps = append(steps,
		wpuhil.FastReplayStep{Name: "fifo-crc", Op: "fifo_write", DataHex: hex.EncodeToString([]byte("123456789"))},
		wpuhil.FastReplayStep{Name: "start-crc", Op: "write_reg", Offset: intp(int(wpuhil.FastRegCtrl)), Value: intp(wpuhil.FastCtrlStart)},
		wpuhil.FastReplayStep{Name: "status-crc", Op: "read_reg", Offset: intp(int(wpuhil.FastRegStatus)), ExpectValue: intp(wpuhil.FastStatusDone)},
		wpuhil.FastReplayStep{Name: "res0", Op: "read_reg", Offset: intp(int(wpuhil.FastRegRes0)), ExpectValue: intp(0x26)},
		wpuhil.FastReplayStep{Name: "res1", Op: "read_reg", Offset: intp(int(wpuhil.FastRegRes1)), ExpectValue: intp(0x39)},
		wpuhil.FastReplayStep{Name: "res2", Op: "read_reg", Offset: intp(int(wpuhil.FastRegRes2)), ExpectValue: intp(0xf4)},
		wpuhil.FastReplayStep{Name: "res3", Op: "read_reg", Offset: intp(int(wpuhil.FastRegRes3)), ExpectValue: intp(0xcb)},
		wpuhil.FastReplayStep{Name: "load-sha", Op: "load", ModuleID: u32p(wpuhil.ModuleSHA256), ImageHex: hex.EncodeToString(img)},
	)
	steps = append(steps, regWrites("shamod", wpuhil.FastRegMod0, wpuhil.ModuleSHA256, 4)...)
	steps = append(steps, regWrites("shalen", wpuhil.FastRegLenLo, 3, 2)...)
	dig := sha256.Sum256([]byte("abc"))
	steps = append(steps,
		wpuhil.FastReplayStep{Name: "fifo-sha", Op: "fifo_write", DataHex: hex.EncodeToString([]byte("abc"))},
		wpuhil.FastReplayStep{Name: "start-sha", Op: "write_reg", Offset: intp(int(wpuhil.FastRegCtrl)), Value: intp(wpuhil.FastCtrlStart)},
		wpuhil.FastReplayStep{Name: "status-sha", Op: "read_reg", Offset: intp(int(wpuhil.FastRegStatus)), ExpectValue: intp(wpuhil.FastStatusDone)},
		wpuhil.FastReplayStep{Name: "digest", Op: "fifo_read", Length: 32, ExpectHex: hex.EncodeToString(dig[:])},
	)
	corpus := wpuhil.FastReplayCorpus{Name: "cmd-test", Steps: steps}
	blob, err := json.Marshal(corpus)
	if err != nil {
		t.Fatal(err)
	}
	path := filepath.Join(t.TempDir(), "fast.json")
	if err := os.WriteFile(path, blob, 0o644); err != nil {
		t.Fatal(err)
	}
	var out bytes.Buffer
	if err := runFastReplay(path, m, time.Second, nil, &out); err != nil {
		t.Fatalf("runFastReplay: %v\n%s", err, out.String())
	}
	if !strings.Contains(out.String(), "RESULT PASS") ||
		!strings.Contains(out.String(), "FASTREPLAY corpus=cmd-test") {
		t.Fatalf("unexpected output:\n%s", out.String())
	}
	if m.Transacts == 0 {
		t.Fatal("mock backend not used")
	}
}

func TestRunFastReplayRejectsInvalidCorpus(t *testing.T) {
	path := filepath.Join(t.TempDir(), "bad.json")
	if err := os.WriteFile(path, []byte(`{"name":"bad","steps":[{"name":"x","op":"nope"}]}`), 0o644); err != nil {
		t.Fatal(err)
	}
	var out bytes.Buffer
	if err := runFastReplay(path, wpuhil.NewMockBackend(), time.Second, nil, &out); err == nil {
		t.Fatal("invalid corpus accepted")
	}
}
