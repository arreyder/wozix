package main

import "testing"

// The old default was dtBaseFrames + dtPerCaseFrames*ncases with no allowance
// for the keyboard delay, so a four-case filtered suite (1,860 frames) left
// only 660 frames after the guest script started (A2-174/A2-177).
const oldFourCaseDefault = 900 + 240*4

func TestDifftestFramesExplicitIsAuthoritative(t *testing.T) {
	for _, tc := range []struct {
		explicit, ncases, want int
	}{
		{5460, 4, 5460},   // A2-178 checksums filtered spec
		{6000, 4, 6000},   // A2-177 rgrep filtered spec
		{24000, 1, 24000}, // acceptance-style explicit budget
	} {
		if got := difftestFrames(tc.explicit, tc.ncases); got != tc.want {
			t.Errorf("difftestFrames(%d,%d)=%d, want explicit %d", tc.explicit, tc.ncases, got, tc.want)
		}
	}
}

func TestOldFourCaseScheduleLeftOnly660Frames(t *testing.T) {
	if oldFourCaseDefault != 1860 {
		t.Fatalf("old four-case default=%d, want 1860", oldFourCaseDefault)
	}
	if post := oldFourCaseDefault - dtKeyDelayFrames; post != 660 {
		t.Fatalf("old four-case post-input window=%d, want 660", post)
	}
}

func TestNewFourCaseDefaultLeavesMeaningfulWindow(t *testing.T) {
	got := difftestFrames(0, 4)
	if got != dtKeyDelayFrames+oldFourCaseDefault {
		t.Errorf("new four-case default=%d, want %d", got, dtKeyDelayFrames+oldFourCaseDefault)
	}
	post := got - dtKeyDelayFrames
	if post != oldFourCaseDefault {
		t.Errorf("new four-case post-input window=%d, want the old total %d", post, oldFourCaseDefault)
	}
	if post < dtBaseFrames {
		t.Errorf("new four-case post-input window=%d, below base %d", post, dtBaseFrames)
	}
}

func TestDefaultBudgetKeepsKeyboardDelayAndGrowsPerCase(t *testing.T) {
	// Every automatic budget must include the keyboard startup delay plus the
	// base and per-case post-input allowance; it must not shrink as cases grow.
	prev := 0
	for _, n := range []int{0, 1, 4, 19, 41, 55} {
		got := difftestFrames(0, n)
		if want := dtKeyDelayFrames + dtBaseFrames + dtPerCaseFrames*n; got != want {
			t.Errorf("difftestFrames(0,%d)=%d, want %d", n, got, want)
		}
		if got <= dtKeyDelayFrames {
			t.Errorf("default for %d cases=%d leaves no post-input window", n, got)
		}
		if prev != 0 && got <= prev {
			t.Errorf("default for %d cases=%d did not grow past %d", n, got, prev)
		}
		prev = got
	}
}

func TestOrdinaryLargeSuiteIsNotShrunk(t *testing.T) {
	// The 41-case unix-tools suite's old default was 10,740; the corrected
	// default must be at least as large plus the keyboard delay.
	const old41 = 900 + 240*41
	got := difftestFrames(0, 41)
	if got < old41+dtKeyDelayFrames {
		t.Errorf("41-case default=%d, want at least %d", got, old41+dtKeyDelayFrames)
	}
}

func TestKeyDelayConstantMatchesHarnessConvention(t *testing.T) {
	// Guard against a silent drive in the A2_KEY_DELAY the difftest env sets.
	if dtKeyDelayFrames != 1200 {
		t.Fatalf("dtKeyDelayFrames=%d, expected the A2_KEY_DELAY convention 1200", dtKeyDelayFrames)
	}
}
