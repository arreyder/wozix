package prof

import (
	"bytes"
	"errors"
	"testing"
)

// A2-1529: folded export -- deterministic sorted `region:$PC cycles`
// lines for scripts/a2zp-advisor.py --profile.
func TestFoldedDeterministicSort(t *testing.T) {
	r := &Result{Locs: map[Loc]*LocStat{
		{"main", 0x2102}:    {Cycles: 20, Count: 10},
		{"main", 0x2005}:    {Cycles: 5, Count: 5},
		{"aux.b03", 0x0600}: {Cycles: 8, Count: 4},
		{"[interrupt]", 0}:  {Cycles: 7},
		{"[irq entry]", 0}:  {Cycles: 0},
		{"main", 0x9999}:    {Cycles: 0, Count: 1},
		{"lc.main", 0xE000}: {Cycles: 3, Count: 3},
	}}
	want := "aux.b03:$0600 8\nlc.main:$E000 3\nmain:$2005 5\nmain:$2102 20\n"
	for i := 0; i < 5; i++ { // map iteration order must not leak
		var buf bytes.Buffer
		if err := r.Folded(&buf); err != nil {
			t.Fatal(err)
		}
		if buf.String() != want {
			t.Fatalf("run %d: folded output\n got %q\nwant %q", i, buf.String(), want)
		}
	}
}

func TestFoldedSkipsSyntheticAndZero(t *testing.T) {
	r := &Result{Locs: map[Loc]*LocStat{
		{"main", 0x1000}:   {Cycles: 0},
		{"[interrupt]", 0}: {Cycles: 9},
		{"[irq entry]", 0}: {Cycles: 9},
	}}
	var buf bytes.Buffer
	if err := r.Folded(&buf); err != nil {
		t.Fatal(err)
	}
	if buf.Len() != 0 {
		t.Fatalf("want empty folded text, got %q", buf.String())
	}
	// nil LocStat (defensive) is skipped too.
	r = &Result{Locs: map[Loc]*LocStat{{Ctx: "main", PC: 0x1000}: nil}}
	if err := r.Folded(&buf); err != nil || buf.Len() != 0 {
		t.Fatalf("nil stat: err=%v out=%q", err, buf.String())
	}
}

type errWriter struct{}

func (errWriter) Write([]byte) (int, error) { return 0, errors.New("boom") }

func TestFoldedWriteError(t *testing.T) {
	r := &Result{Locs: map[Loc]*LocStat{{"main", 0x1000}: {Cycles: 1}}}
	if err := r.Folded(errWriter{}); err == nil {
		t.Fatal("want write error")
	}
}
