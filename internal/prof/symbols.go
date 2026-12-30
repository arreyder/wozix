package prof

import (
	"bufio"
	"debug/elf"
	"fmt"
	"os"
	"regexp"
	"sort"
	"strconv"
	"strings"
)

// Sym is a code symbol in one memory context.
type Sym struct {
	Name string
	Addr uint16
	Size uint16 // 0 = unknown (extends to the next symbol, at most MaxGap)
	// exact marks a symbol loaded by LoadWindow: the caller declared it the
	// authoritative source for its address range (A2-1068).
	exact bool
}

// MaxGap bounds how far an unsized symbol extends.
const MaxGap = 0x1000

// rng is a half-open address range [lo, hi).
type rng struct{ lo, hi uint32 }

// Symtab holds symbols per memory context ("main", "rom", "aux.b03", ...).
type Symtab struct {
	byCtx   map[string][]Sym
	exact   map[string][]Sym             // LoadWindow symbols, authoritative in their claims
	claims  map[string][]rng             // ranges where plain symbols are dropped (A2-1068)
	merged  map[string][]Sym             // list() cache
	learned map[string]map[uint16]string // names harvested from MAME's disassembly
	sorted  map[string]bool
}

func NewSymtab() *Symtab {
	return &Symtab{byCtx: map[string][]Sym{}, exact: map[string][]Sym{},
		claims: map[string][]rng{}, merged: map[string][]Sym{},
		learned: map[string]map[uint16]string{}, sorted: map[string]bool{}}
}

// Add adds one symbol.
func (t *Symtab) Add(ctx string, s Sym) {
	t.byCtx[ctx] = append(t.byCtx[ctx], s)
	t.sorted[ctx] = false
}

// Claim declares that [lo, hi) in ctx is described by an exact symbol source
// (A2-1068): plain symbols already loaded there are ignored, later Add calls
// cannot reintroduce them, and a symbol inside the range never extends past
// its end.  LoadWindow claims and fills a range in one step.
func (t *Symtab) Claim(ctx string, lo, hi uint32) {
	if lo >= hi {
		return
	}
	t.claims[ctx] = append(t.claims[ctx], rng{lo, hi})
	t.sorted[ctx] = false
}

// LoadWindow reads an ld65 -Ln file and claims [lo, hi) for ctx: the file's
// labels inside the range become the authoritative (exact) source for it, any
// plain symbol in the range is dropped, and later plain loads cannot add
// symbols there.  Labels outside the range are ignored.  Use it for code a
// build stages at a fixed address (e.g. the direct kernel's LC page) so a
// stale label set for the same addresses cannot win (A2-1068).
func (t *Symtab) LoadWindow(ctx string, lo, hi uint32, path string) (int, error) {
	syms, err := parseLabels(path)
	if err != nil {
		return 0, err
	}
	t.Claim(ctx, lo, hi)
	n := 0
	for _, s := range syms {
		if uint32(s.Addr) < lo || uint32(s.Addr) >= hi {
			continue
		}
		s.exact = true
		t.exact[ctx] = append(t.exact[ctx], s)
		n++
	}
	t.sorted[ctx] = false
	return n, nil
}

// Learn records a name MAME printed for a call/jump target.
func (t *Symtab) Learn(ctx string, addr uint16, name string) {
	if t.learned[ctx] == nil {
		t.learned[ctx] = map[uint16]string{}
	}
	if _, ok := t.learned[ctx][addr]; !ok {
		t.learned[ctx][addr] = name
		t.Add(ctx, Sym{Name: name, Addr: addr})
	}
}

// skipLabel filters linker/segment symbols and assembler locals.
func skipLabel(name string) bool {
	return strings.HasPrefix(name, "__") || strings.HasPrefix(name, "@") || strings.Contains(name, "::") || name == ""
}

// parseLabels reads an ld65 -Ln file ("al 002000 .name") into symbols.
func parseLabels(path string) ([]Sym, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	var out []Sym
	sc := bufio.NewScanner(f)
	for sc.Scan() {
		fs := strings.Fields(sc.Text())
		if len(fs) != 3 || fs[0] != "al" {
			continue
		}
		a, err := strconv.ParseUint(fs[1], 16, 32)
		name := strings.TrimPrefix(fs[2], ".")
		if err != nil || a > 0xFFFF || skipLabel(name) {
			continue
		}
		out = append(out, Sym{Name: name, Addr: uint16(a)})
	}
	return out, sc.Err()
}

// LoadLabels reads an ld65 -Ln file ("al 002000 .name").
func (t *Symtab) LoadLabels(ctx, path string) (int, error) {
	syms, err := parseLabels(path)
	if err != nil {
		return 0, err
	}
	for _, s := range syms {
		t.Add(ctx, s)
	}
	return len(syms), nil
}

// LoadELF reads function symbols (with sizes) from an LLVM-MOS ELF.
func (t *Symtab) LoadELF(ctx, path string) (int, error) {
	f, err := elf.Open(path)
	if err != nil {
		return 0, err
	}
	defer f.Close()
	syms, err := f.Symbols()
	if err != nil {
		return 0, err
	}
	n := 0
	for _, s := range syms {
		if elf.ST_TYPE(s.Info) != elf.STT_FUNC || s.Value > 0xFFFF || s.Name == "" {
			continue
		}
		t.Add(ctx, Sym{Name: s.Name, Addr: uint16(s.Value), Size: uint16(min(s.Size, 0xFFFF))})
		n++
	}
	return n, nil
}

var ccLocal = regexp.MustCompile(`^L[0-9A-F]{4}$`)

// LoadDbg reads an ld65 --dbgfile: .proc scopes (cc65 C functions, ca65
// .proc) become sized symbols; other labels outside every proc (runtime
// entry points like pushax) are added unsized. cc65 locals (Lxxxx) and
// cheap locals are skipped.
func (t *Symtab) LoadDbg(ctx, path string) (int, error) {
	b, err := os.ReadFile(path)
	if err != nil {
		return 0, err
	}
	type rec map[string]string
	parse := func(l string) rec {
		r := rec{}
		for _, kv := range strings.Split(l, ",") {
			if k, v, ok := strings.Cut(kv, "="); ok {
				r[k] = strings.Trim(v, `"`)
			}
		}
		return r
	}
	syms := map[string]rec{}
	var scopes []rec
	for _, l := range strings.Split(string(b), "\n") {
		kind, rest, ok := strings.Cut(l, "\t")
		if !ok {
			continue
		}
		switch kind {
		case "sym":
			r := parse(rest)
			syms[r["id"]] = r
		case "scope":
			scopes = append(scopes, parse(rest))
		}
	}
	val := func(r rec) (uint16, bool) {
		v, err := strconv.ParseUint(strings.TrimPrefix(r["val"], "0x"), 16, 32)
		return uint16(v), err == nil && v <= 0xFFFF
	}
	type rng struct{ lo, hi uint32 }
	var procs []rng
	n := 0
	for _, sc := range scopes {
		if sc["type"] != "scope" || sc["sym"] == "" {
			continue
		}
		sy, ok := syms[sc["sym"]]
		a, ok2 := val(sy)
		size, err := strconv.ParseUint(sc["size"], 10, 16)
		if !ok || !ok2 || err != nil || size == 0 {
			continue
		}
		t.Add(ctx, Sym{Name: sy["name"], Addr: a, Size: uint16(size)})
		procs = append(procs, rng{uint32(a), uint32(a) + uint32(size)})
		n++
	}
outer:
	for _, sy := range syms {
		name := sy["name"]
		a, ok := val(sy)
		if sy["type"] != "lab" || !ok || skipLabel(name) || ccLocal.MatchString(name) {
			continue
		}
		for _, p := range procs {
			if uint32(a) >= p.lo && uint32(a) < p.hi {
				continue outer
			}
		}
		t.Add(ctx, Sym{Name: name, Addr: a})
		n++
	}
	return n, nil
}

// Load picks the loader by file extension: .elf -> ELF, .dbg -> ld65
// debug file (sized), else ld65 -Ln labels.
func (t *Symtab) Load(ctx, path string) (int, error) {
	switch {
	case strings.HasSuffix(path, ".elf"):
		return t.LoadELF(ctx, path)
	case strings.HasSuffix(path, ".dbg"):
		return t.LoadDbg(ctx, path)
	}
	return t.LoadLabels(ctx, path)
}

func (t *Symtab) list(ctx string) []Sym {
	if !t.sorted[ctx] {
		// plain symbols, minus any claimed range, plus the exact symbols
		l := make([]Sym, 0, len(t.byCtx[ctx])+len(t.exact[ctx]))
		for _, s := range t.byCtx[ctx] {
			if t.claimed(ctx, s.Addr) {
				continue
			}
			l = append(l, s)
		}
		l = append(l, t.exact[ctx]...)
		sort.SliceStable(l, func(i, j int) bool {
			if l[i].Addr != l[j].Addr {
				return l[i].Addr < l[j].Addr
			}
			if l[i].exact != l[j].exact {
				return l[i].exact
			}
			return l[i].Size > l[j].Size
		})
		// keep the first name per address (labels files list aliases; an
		// exact symbol beats a plain one at the same address)
		out := l[:0]
		for i, s := range l {
			if i > 0 && s.Addr == out[len(out)-1].Addr {
				continue
			}
			out = append(out, s)
		}
		t.merged[ctx], t.sorted[ctx] = out, true
	}
	return t.merged[ctx]
}

// wildcardMatch reports whether the wildcard context c (e.g. "aux.b*")
// applies to ctx.
func wildcardMatch(c, ctx string) bool {
	return strings.HasSuffix(c, "*") && strings.HasPrefix(ctx, c[:len(c)-1])
}

// claimed reports whether addr is in a range claimed for ctx (directly or by
// a wildcard context).
func (t *Symtab) claimed(ctx string, addr uint16) bool {
	for c, rs := range t.claims {
		if c != ctx && !wildcardMatch(c, ctx) {
			continue
		}
		for _, r := range rs {
			if uint32(addr) >= r.lo && uint32(addr) < r.hi {
				return true
			}
		}
	}
	return false
}

// claimEnd is the end of the tightest claimed range containing addr (0x10000
// when the address is unclaimed); an unsized symbol never extends past it.
func (t *Symtab) claimEnd(ctx string, addr uint16) uint32 {
	end := uint32(0x10000)
	for c, rs := range t.claims {
		if c != ctx && !wildcardMatch(c, ctx) {
			continue
		}
		for _, r := range rs {
			if uint32(addr) >= r.lo && uint32(addr) < r.hi && r.hi < end {
				end = r.hi
			}
		}
	}
	return end
}

// Lookup returns the symbol containing pc in ctx. Symbols loaded under a
// context ending in "*" (e.g. "aux.b*": a maux process in whichever
// RAMWorks bank it got) apply to every context with that prefix that has
// no symbol of its own there.
func (t *Symtab) Lookup(ctx string, pc uint16) (Sym, bool) {
	if s, ok := t.lookup(ctx, pc); ok {
		return s, true
	}
	for c := range t.exact {
		if wildcardMatch(c, ctx) {
			if s, ok := t.lookup(c, pc); ok {
				return s, true
			}
		}
	}
	for c := range t.byCtx {
		if wildcardMatch(c, ctx) {
			if s, ok := t.lookup(c, pc); ok {
				return s, true
			}
		}
	}
	return Sym{}, false
}

func (t *Symtab) lookup(ctx string, pc uint16) (Sym, bool) {
	l := t.list(ctx)
	i := sort.Search(len(l), func(i int) bool { return l[i].Addr > pc }) - 1
	if i < 0 {
		return Sym{}, false
	}
	s := l[i]
	end := uint32(s.Addr) + uint32(s.Size)
	if s.Size == 0 {
		end = uint32(s.Addr) + MaxGap
		if i+1 < len(l) {
			end = min(end, uint32(l[i+1].Addr))
		}
		if ce := t.claimEnd(ctx, s.Addr); ce < end {
			end = ce
		}
	}
	if uint32(pc) >= end {
		return Sym{}, false
	}
	return s, true
}

// Name returns a display name for (ctx, pc): the symbol, or ctx:$XX00 page.
func (t *Symtab) Name(ctx string, pc uint16) (string, bool) {
	if s, ok := t.Lookup(ctx, pc); ok {
		if ctx == "main" || ctx == "app" {
			return s.Name, true
		}
		return ctx + ":" + s.Name, true
	}
	return fmt.Sprintf("%s:$%02X00", ctx, pc>>8), false
}

// Funcs returns the symbols of ctx in address order.
func (t *Symtab) Funcs(ctx string) []Sym { return t.list(ctx) }
