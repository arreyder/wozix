package wpuhil

import (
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

func intPtr(v int) *int        { return &v }
func uint32p(v uint32) *uint32 { return &v }
