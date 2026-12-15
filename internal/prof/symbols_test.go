package prof

import (
	"os"
	"path/filepath"
	"testing"
)

// writeLabels writes an ld65 -Ln style label file ("al AAAA .name").
func writeLabels(t *testing.T, lines ...string) string {
	t.Helper()
	path := filepath.Join(t.TempDir(), "labels.lbl")
	body := ""
	for _, l := range lines {
		body += l + "\n"
	}
	if err := os.WriteFile(path, []byte(body), 0o644); err != nil {
		t.Fatal(err)
	}
	return path
}

// TestLoadWindowBeatsStaleCutseg is the A2-1068 case: the direct kernel's
// Merlin32 listing names $E000-$E2FF after the non-resident cutseg.s segment
// (e.g. _shape at $E1B2), while the resident code is copyin.s + bulkio.s at
// $E000-$E1FF.  A window claim with the exact ca65 labels must win.
func TestLoadWindowBeatsStaleCutseg(t *testing.T) {
	stale := writeLabels(t,
		"al DF00 .KEEP_OUTSIDE",
		"al E000 .CSEG_CUT",
		"al E1B2 ._shape",
		"al E1EF .CSEG_IRQWRAP",
		"al E300 .ozunid_1019",
	)
	copyin := writeLabels(t,
		"al E000 .copyin_lc",
		"al E0B6 .@fdlo", // locals are skipped by the loader
	)
	bulkio := writeLabels(t,
		"al E100 .bulk_irq_entry",
		"al E190 .copy",
		"al E1FD .pages",
		"al E1FE .first",
	)

	st := NewSymtab()
	if _, err := st.LoadLabels("lc.main", stale); err != nil {
		t.Fatal(err)
	}
	if _, err := st.LoadWindow("lc.main", 0xE000, 0xE200, copyin); err != nil {
		t.Fatal(err)
	}
	if _, err := st.LoadWindow("lc.main", 0xE000, 0xE200, bulkio); err != nil {
		t.Fatal(err)
	}
	st.Claim("lc.main", 0xE200, 0x10000)

	// the copy engine is `copy`, not the stale cutseg `_shape`
	if s, ok := st.Lookup("lc.main", 0xE1B2); !ok || s.Name != "copy" || s.Addr != 0xE190 {
		t.Fatalf("$E1B2 = %+v, %v; want copy at $E190", s, ok)
	}
	if s, ok := st.Lookup("lc.main", 0xE1C0); !ok || s.Name != "copy" {
		t.Fatalf("$E1C0 = %+v, %v; want copy", s, ok)
	}
	// the copyin page
	if s, ok := st.Lookup("lc.main", 0xE000); !ok || s.Name != "copyin_lc" {
		t.Fatalf("$E000 = %+v, %v; want copyin_lc", s, ok)
	}
	if s, ok := st.Lookup("lc.main", 0xE0B6); !ok || s.Name != "copyin_lc" {
		t.Fatalf("$E0B6 = %+v, %v; want copyin_lc (locals skipped)", s, ok)
	}
	// the claimed tail must not inherit the last bulkio label
	if s, ok := st.Lookup("lc.main", 0xE600); ok {
		t.Fatalf("$E600 = %+v, want page-named (claim bound)", s)
	}
	if name, ok := st.Name("lc.main", 0xE600); ok || name != "lc.main:$E600" {
		t.Fatalf("$E600 name = %q, %v; want lc.main:$E600", name, ok)
	}
	// symbols outside the window keep resolving
	if s, ok := st.Lookup("lc.main", 0xDF10); !ok || s.Name != "KEEP_OUTSIDE" {
		t.Fatalf("$DF10 = %+v, %v; want KEEP_OUTSIDE", s, ok)
	}
}

// TestClaimDropsLaterAdds checks that a claim blocks plain symbols added after
// it, and that LoadWindow followed by a plain load cannot be poisoned.
func TestClaimDropsLaterAdds(t *testing.T) {
	exact := writeLabels(t, "al E100 .copy")
	st := NewSymtab()
	if _, err := st.LoadWindow("lc.main", 0xE000, 0xE200, exact); err != nil {
		t.Fatal(err)
	}
	st.Claim("lc.main", 0xE200, 0x10000)
	st.Add("lc.main", Sym{Name: "stale_after", Addr: 0xE1B2})
	st.Add("lc.main", Sym{Name: "stale_tail", Addr: 0xE250})
	st.Learn("lc.main", 0xE180, "MAME:noise")
	if s, ok := st.Lookup("lc.main", 0xE180); !ok || s.Name != "copy" {
		t.Fatalf("$E180 = %+v, %v; want copy (no fragment of stale loads)", s, ok)
	}
	if s, ok := st.Lookup("lc.main", 0xE250); ok {
		t.Fatalf("$E250 = %+v, want dropped", s)
	}
}

// TestWindowWildcard checks the aux-side LC contexts, whose names carry the
// RAMWorks bank (lc.aux.b03), get the same exact labels and claim.
func TestWindowWildcard(t *testing.T) {
	exact := writeLabels(t, "al E190 .copy")
	st := NewSymtab()
	if _, err := st.LoadWindow("lc.aux.b*", 0xE000, 0xE200, exact); err != nil {
		t.Fatal(err)
	}
	if s, ok := st.Lookup("lc.aux.b03", 0xE1B2); !ok || s.Name != "copy" {
		t.Fatalf("$E1B2 in lc.aux.b03 = %+v, %v; want copy", s, ok)
	}
	if _, ok := st.Lookup("lc.aux.b03", 0xE600); ok {
		t.Fatalf("$E600 in lc.aux.b03 should be page-named")
	}
}

// TestAliasesKeepFirstAndSizeOrder guards the pre-A2-1068 behavior: within a
// labels file the first name at an address wins, and a sized symbol beats an
// unsized one at the same address.
func TestAliasesKeepFirstAndSizeOrder(t *testing.T) {
	st := NewSymtab()
	st.Add("main", Sym{Name: "start", Addr: 0x2000})
	st.Add("main", Sym{Name: "main_entry", Addr: 0x2000})
	st.Add("main", Sym{Name: "sized", Addr: 0x2100, Size: 0x20})
	st.Add("main", Sym{Name: "unsized", Addr: 0x2100})
	if s, _ := st.Lookup("main", 0x2000); s.Name != "start" {
		t.Fatalf("alias = %q, want start", s.Name)
	}
	if s, _ := st.Lookup("main", 0x2100); s.Name != "sized" {
		t.Fatalf("sized = %q, want sized", s.Name)
	}
}

// TestUnsizedBoundsUnclaimed keeps the existing MaxGap/next-symbol rule when
// no claim is involved.
func TestUnsizedBoundsUnclaimed(t *testing.T) {
	st := NewSymtab()
	st.Add("main", Sym{Name: "lo", Addr: 0x2000})
	st.Add("main", Sym{Name: "hi", Addr: 0x2100})
	if s, ok := st.Lookup("main", 0x20FF); !ok || s.Name != "lo" {
		t.Fatalf("$20FF = %+v, %v; want lo", s, ok)
	}
	if s, ok := st.Lookup("main", 0x2100); !ok || s.Name != "hi" {
		t.Fatalf("$2100 = %+v, %v; want hi", s, ok)
	}
	st.Add("main", Sym{Name: "far", Addr: 0x4000})
	if _, ok := st.Lookup("main", 0x3900); ok {
		t.Fatalf("$3900 should be past MaxGap")
	}
}
