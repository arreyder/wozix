package wpuhil

import (
	"bytes"
	"encoding/binary"
	"encoding/hex"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func mockRegFile() (*RegFile, *MockBackend) {
	m := NewMockBackend()
	return NewRegFile(m, 0x0001, time.Second), m
}

func TestReplayDefaultCorpusMock(t *testing.T) {
	c, err := DefaultCorpus()
	if err != nil {
		t.Fatal(err)
	}
	rf, m := mockRegFile()
	rep := Replay(rf, c)
	for _, s := range rep.Steps {
		if !s.Pass {
			t.Errorf("step %s: %s", s.Name, s.Detail)
		}
	}
	if !rep.OK() || rep.Passed != len(c.Steps) {
		t.Fatalf("rep passed=%d failed=%d steps=%d", rep.Passed, rep.Failed, len(c.Steps))
	}
	if rep.Transacts == 0 || m.Transacts != rep.Transacts {
		t.Fatalf("transacts rep=%d mock=%d", rep.Transacts, m.Transacts)
	}
	if rf.C.FramesForwarded+rf.C.SoftResets != uint64(rep.Transacts) {
		t.Fatalf("forwarded=%d resets=%d transacts=%d", rf.C.FramesForwarded, rf.C.SoftResets, rep.Transacts)
	}
	t.Logf("elapsed=%v counters=%+v", rep.Elapsed, rep.Counters)
}

func TestReplayFileCorpusMock(t *testing.T) {
	b, err := os.ReadFile(filepath.Join("testdata", "replay_corpus.json"))
	if err != nil {
		t.Fatal(err)
	}
	c, err := LoadCorpus(b)
	if err != nil {
		t.Fatal(err)
	}
	rf, _ := mockRegFile()
	rep := Replay(rf, c)
	if !rep.OK() {
		for _, s := range rep.Steps {
			if !s.Pass {
				t.Errorf("step %s: %s", s.Name, s.Detail)
			}
		}
		t.Fatalf("file corpus failed=%d", rep.Failed)
	}
}

func TestReplayDeterministic(t *testing.T) {
	c, _ := DefaultCorpus()
	var prev []string
	for run := 0; run < 2; run++ {
		rf, _ := mockRegFile()
		rep := Replay(rf, c)
		var lines []string
		for _, s := range rep.Steps {
			lines = append(lines, s.Name+"|"+s.Detail)
		}
		lines = append(lines, string(rune(rep.Passed))+"|"+string(rune(rep.Failed)))
		if prev != nil && strings.Join(lines, "\n") != strings.Join(prev, "\n") {
			t.Fatalf("run %d differs:\n%s\nvs\n%s", run, lines, prev)
		}
		prev = lines
	}
}

func TestReplayDetectsWrongExpectation(t *testing.T) {
	c, _ := DefaultCorpus()
	c.Steps = []ReplayStep{{Name: "ping", Type: TPing, ExpectStatus: intPtr(9)}}
	rf, _ := mockRegFile()
	rep := Replay(rf, c)
	if rep.OK() || rep.Failed != 1 {
		t.Fatalf("wrong expectation not detected: %+v", rep)
	}
}

func TestMockIdentifyAndCapsPin(t *testing.T) {
	m := NewMockBackend()
	id, err := Identify(m, time.Second)
	if err != nil {
		t.Fatal(err)
	}
	if id.BoardID != BoardA2Pico2 || id.ABI != 1 || id.Slot != 6 {
		t.Fatalf("identity %+v", id)
	}
	if len(id.CapsRaw) != 20 {
		t.Fatalf("caps len %d", len(id.CapsRaw))
	}
}

func TestMockStagedExecAndList(t *testing.T) {
	rf, _ := mockRegFile()
	c := ReplayCorpus{Name: "staged", Steps: []ReplayStep{
		{Name: "begin_load", Type: TLoadBegin, ModuleID: uint32p(7), TotalLen: 3, ExpectStatus: intPtr(0)},
		{Name: "chunk", Type: TLoadChunk, ModuleID: uint32p(7), Offset: 0, DataASCII: "mod", ExpectStatus: intPtr(0)},
		{Name: "end_load", Type: TLoadEnd, ExpectStatus: intPtr(0)},
		{Name: "exec_begin", Type: TExecBegin, ModuleID: uint32p(7), DataASCII: "123456789", ExpectStatus: intPtr(0)},
		{Name: "exec_chunk", Type: TExecChunk, ModuleID: uint32p(7), Offset: 0, DataASCII: "123456789", ExpectStatus: intPtr(0)},
		{Name: "exec_end", Type: TExecEnd, ExpectStatus: intPtr(0), ExpectCRC32: "0xCBF43926"},
		{Name: "list", Type: TListModules, ExpectStatus: intPtr(0)},
	}}
	rep := Replay(rf, c)
	if !rep.OK() {
		for _, s := range rep.Steps {
			if !s.Pass {
				t.Errorf("step %s: %s", s.Name, s.Detail)
			}
		}
	}
}

func TestLoadCorpusRejectsUnknownAndEmpty(t *testing.T) {
	if _, err := LoadCorpus([]byte(`{"name":"x","steps":[{"name":"a","bogus":1}]}`)); err == nil {
		t.Fatal("unknown field accepted")
	}
	if _, err := LoadCorpus([]byte(`{"name":"x","steps":[]}`)); err == nil {
		t.Fatal("empty corpus accepted")
	}
}

func TestReplayMultiOpsCorpusMock(t *testing.T) {
	blob, err := os.ReadFile(filepath.Join("testdata", "replay_multiops_corpus.json"))
	if err != nil {
		t.Fatal(err)
	}
	c, err := LoadCorpus(blob)
	if err != nil {
		t.Fatal(err)
	}
	if c.Name != "file-multiops" {
		t.Fatalf("corpus name %q", c.Name)
	}
	var loads, unloads, execVectors int
	for _, s := range c.Steps {
		switch {
		case s.Op == "" && s.Type == TLoadBegin:
			loads++
		case s.Op == "" && s.Type == TUnload:
			unloads++
		case s.Op == "" && s.Type == TExec && s.ExpectStatus != nil &&
			*s.ExpectStatus == 0 && s.ExpectCRC32 != "":
			execVectors++
		}
	}
	if loads < 2 || unloads < 2 || execVectors < 2 {
		t.Fatalf("multi-op corpus lacks coverage: loads=%d unloads=%d vectors=%d",
			loads, unloads, execVectors)
	}
	type replayRun struct {
		lines []string
		trace string
	}
	run := func() replayRun {
		rf, m := mockRegFile()
		var trace bytes.Buffer
		rf.Log = &trace
		rep := Replay(rf, c)
		if !rep.OK() {
			for _, s := range rep.Steps {
				if !s.Pass {
					t.Errorf("step %s: %s", s.Name, s.Detail)
				}
			}
			t.Fatalf("multi-op corpus passed=%d failed=%d", rep.Passed, rep.Failed)
		}
		if rep.Passed != len(c.Steps) {
			t.Fatalf("passed=%d steps=%d", rep.Passed, len(c.Steps))
		}
		if rep.Transacts == 0 || m.Transacts != rep.Transacts {
			t.Fatalf("transacts rep=%d mock=%d", rep.Transacts, m.Transacts)
		}
		if len(m.loaded) != 0 {
			t.Fatalf("modules remain loaded after unload/reset: %v", m.loaded)
		}
		if rf.C.FramesMalformedLocal != 0 || rf.C.Timeouts != 0 ||
			rf.C.IOErrors != 0 || rf.C.TXOverflow != 0 {
			t.Fatalf("unexpected replay faults: %+v", rf.C)
		}
		lines := make([]string, 0, len(rep.Steps))
		for _, s := range rep.Steps {
			lines = append(lines, s.Name+"|"+s.Detail)
		}
		return replayRun{lines: lines, trace: trace.String()}
	}
	r1, r2 := run(), run()
	if strings.Join(r1.lines, "\n") != strings.Join(r2.lines, "\n") {
		t.Fatalf("multi-op replay not deterministic:\n%s\nvs\n%s",
			strings.Join(r1.lines, "\n"), strings.Join(r2.lines, "\n"))
	}
	if r1.trace == "" || r1.trace != r2.trace {
		t.Fatalf("register trace not deterministic (len1=%d len2=%d)", len(r1.trace), len(r2.trace))
	}
	if !strings.Contains(r1.trace, "W 6 ") || !strings.Contains(r1.trace, "R 8 ") {
		t.Fatal("register trace lacks TX writes / RX count reads")
	}
}

func TestReplayMultiOpsDetectsSecondCycleMismatch(t *testing.T) {
	blob, err := os.ReadFile(filepath.Join("testdata", "replay_multiops_corpus.json"))
	if err != nil {
		t.Fatal(err)
	}
	c, err := LoadCorpus(blob)
	if err != nil {
		t.Fatal(err)
	}
	const target = "exec_b_fox"
	found := false
	for i := range c.Steps {
		if c.Steps[i].Name == target {
			c.Steps[i].ExpectCRC32 = "0x00000000"
			c.Steps[i].ExpectPayloadHex = ""
			found = true
		}
	}
	if !found {
		t.Fatalf("target step %q missing", target)
	}
	rf, _ := mockRegFile()
	rep := Replay(rf, c)
	if rep.OK() || rep.Failed == 0 {
		t.Fatalf("wrong second-cycle expectation not detected: %+v", rep)
	}
	failedName := ""
	for _, s := range rep.Steps {
		if s.Name == target {
			break
		}
		if !s.Pass {
			t.Fatalf("unexpected earlier failure %s: %s", s.Name, s.Detail)
		}
	}
	for _, s := range rep.Steps {
		if !s.Pass {
			failedName = s.Name
			break
		}
	}
	if failedName != target {
		t.Fatalf("first failure %q, want %q", failedName, target)
	}
}

func TestMockListModulesSorted(t *testing.T) {
	m := NewMockBackend()
	load := func(id uint32, data []byte, seq byte) {
		t.Helper()
		p := binary.LittleEndian.AppendUint32(nil, id)
		p = binary.LittleEndian.AppendUint16(p, uint16(len(data)))
		if f, err := m.Transact(Frame{Type: TLoadBegin, Seq: seq, Payload: p}.Encode(), time.Second); err != nil || f.Status != StOK {
			t.Fatalf("load begin %d: %+v err=%v", id, f, err)
		}
		cp := append(binary.LittleEndian.AppendUint16(nil, 0), data...)
		if f, err := m.Transact(Frame{Type: TLoadChunk, Seq: seq, Payload: cp}.Encode(), time.Second); err != nil || f.Status != StOK {
			t.Fatalf("load chunk %d: %+v err=%v", id, f, err)
		}
		if f, err := m.Transact(Frame{Type: TLoadEnd, Seq: seq}.Encode(), time.Second); err != nil || f.Status != StOK {
			t.Fatalf("load end %d: %+v err=%v", id, f, err)
		}
	}
	// Load in descending ID order; LIST_MODULES must still report ascending IDs.
	load(0x55, []byte("twelve-bytes"), 0x20)
	load(0x54, []byte("crc32.wpu!!"), 0x21)
	const want = "0402540000000b0000000100550000000c0000000100"
	for i := 0; i < 64; i++ {
		f, err := m.Transact(Frame{Type: TListModules, Seq: byte(i)}.Encode(), time.Second)
		if err != nil || f.Type != TListModules|RspBit || f.Status != StOK {
			t.Fatalf("list %d: %+v err=%v", i, f, err)
		}
		if got := hex.EncodeToString(f.Payload); got != want {
			t.Fatalf("list %d payload=%s want %s", i, got, want)
		}
	}
}

func intPtr(v int) *int        { return &v }
func uint32p(v uint32) *uint32 { return &v }
