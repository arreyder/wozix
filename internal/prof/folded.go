package prof

import (
	"fmt"
	"io"
	"sort"
	"strings"
)

// Folded writes the profile as folded text, one line per executed
// location: `region:$PC cycles`.  Lines are sorted by region then PC so
// the export is byte-deterministic across runs (Result.Locs is a map).
//
// The region label is the capture's memory context (main, aux.bNN,
// lc.*, rom, slotN ...) and is only a tag: consumers such as
// scripts/a2zp-advisor.py --profile key cycles by PC, so feed the slice
// whose PC space matches the artifact.  Synthetic stack locations
// ([interrupt], [irq entry]) carry no executable PC and are skipped, as
// are locations with no recorded cycles.
func (r *Result) Folded(w io.Writer) error {
	locs := make([]Loc, 0, len(r.Locs))
	for l, st := range r.Locs {
		if st == nil || st.Cycles == 0 || strings.HasPrefix(l.Ctx, "[") {
			continue
		}
		locs = append(locs, l)
	}
	sort.Slice(locs, func(i, j int) bool {
		if locs[i].Ctx != locs[j].Ctx {
			return locs[i].Ctx < locs[j].Ctx
		}
		return locs[i].PC < locs[j].PC
	})
	for _, l := range locs {
		if _, err := fmt.Fprintf(w, "%s:$%04X %d\n", l.Ctx, l.PC, r.Locs[l].Cycles); err != nil {
			return err
		}
	}
	return nil
}
