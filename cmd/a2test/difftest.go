package main

// a2test difftest: run the same command lines on maux (in MAME) and on the
// Linux host, then compare stdout, stderr, exit status and the files each
// left behind. docs/difftest.md describes the spec format and the rules
// for what may and may not be normalised.

import (
	"bytes"
	"context"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"math/rand"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"time"

	"apple2-lab/internal/emu"
	"apple2-lab/internal/prodos"
)

type dtContent struct {
	Text   *string `json:"text,omitempty"`
	Hex    *string `json:"hex,omitempty"`
	Random int     `json:"random,omitempty"` // bytes of seeded pseudo-random data
	Seed   int64   `json:"seed,omitempty"`
	Repeat *string `json:"repeat,omitempty"` // Text repeated Count times
	Count  int     `json:"count,omitempty"`
	File   string  `json:"file,omitempty"` // repository-relative fixture file
}

func (c dtContent) bytes() ([]byte, error) {
	switch {
	case c.Text != nil:
		return []byte(*c.Text), nil
	case c.Hex != nil:
		return hex.DecodeString(*c.Hex)
	case c.Repeat != nil:
		return bytes.Repeat([]byte(*c.Repeat), c.Count), nil
	case c.File != "":
		return os.ReadFile(p(c.File))
	case c.Random > 0:
		b := make([]byte, c.Random)
		rand.New(rand.NewSource(c.Seed)).Read(b)
		return b, nil
	}
	return []byte{}, nil
}

type dtCase struct {
	Name    string               `json:"name"`
	Args    []string             `json:"args"`
	RefArgs []string             `json:"ref_args,omitempty"` // Linux command line, default Args
	Stdin   *dtContent           `json:"stdin,omitempty"`
	Files   map[string]dtContent `json:"files,omitempty"`
	// Stderr: "exact", "present" (default: both empty or both non-empty),
	// or "ignore". Messages differ in wording between implementations;
	// the default still catches one side failing silently.
	Stderr string `json:"stderr,omitempty"`
	// Input: how text fixtures (files and stdin) are encoded on the maux
	// side only: "raw" (default, byte-identical), "cr" (LF -> $0D) or
	// "hicr" (LF -> $0D, bit 7 set on every byte: maux's own text
	// convention). The Linux side always gets the bytes as written.
	Input string `json:"input,omitempty"`
	// Stdout: "exact" (default) or "fields": compare whitespace-separated
	// fields line by line, for output whose padding POSIX leaves open
	// (wc). Declared per case, never applied by default.
	Stdout string `json:"stdout,omitempty"`
	// Known: a documented, understood difference. A mismatch is reported
	// as KNOWN (not hidden, not counted as a pass); a match as FIXED.
	Known string `json:"known,omitempty"`
}

type dtSpec struct {
	Suite  string   `json:"suite"`
	Image  string   `json:"image"`
	Frames int      `json:"frames"`
	Ref    []string `json:"reference_versions"` // commands whose first --version line is recorded
	// RefPrefix is prepended to argv[0] for the Linux side when a case has
	// no ref_args: "gnu" selects GNU coreutils on hosts (Ubuntu 26.04+)
	// whose plain names are uutils.
	RefPrefix string   `json:"reference_prefix,omitempty"`
	Cases     []dtCase `json:"cases"`
}

type dtSide struct {
	Stdout     string            `json:"stdout"`
	StdoutEnc  string            `json:"stdout_encoding,omitempty"` // maux: maux-text | raw | empty | mixed
	Stderr     string            `json:"stderr"`
	Status     int               `json:"status"`
	Files      map[string]string `json:"files"` // name (lower case) -> sha-ish summary
	filesBytes map[string][]byte
}

type dtResult struct {
	Name       string   `json:"name"`
	Args       []string `json:"args"`
	Verdict    string   `json:"verdict"` // PASS FAIL KNOWN FIXED ERROR
	Mismatches []string `json:"mismatches,omitempty"`
	Known      string   `json:"known,omitempty"`
	Maux       *dtSide  `json:"maux,omitempty"`
	Linux      *dtSide  `json:"linux,omitempty"`
	Error      string   `json:"error,omitempty"`
}

type dtReport struct {
	Suite     string            `json:"suite"`
	Image     string            `json:"image"`
	When      string            `json:"when"`
	Reference map[string]string `json:"reference_versions"`
	Counts    map[string]int    `json:"counts"`
	Results   []dtResult        `json:"results"`
}

// ProDOS names: a letter, then letters, digits or '.', 15 at most. "ZZ"
// names are the harness's own (ZZIN, ZZOUT, ZZERR, ZZRC).
var prodosName = regexp.MustCompile(`^[A-Za-z][A-Za-z0-9.]{0,14}$`)

// What maux's sh is given: plain printable words, single-quoted when
// needed. Anything else is rejected rather than escaped imperfectly.
var shSafe = regexp.MustCompile(`^[A-Za-z0-9_./=:,+%@-]+$`)

func shWord(a string) (string, error) {
	if shSafe.MatchString(a) {
		return a, nil
	}
	if strings.ContainsAny(a, "'\n\r") || strings.IndexFunc(a, func(r rune) bool { return r < 0x20 || r > 0x7e }) >= 0 {
		return "", fmt.Errorf("argument %q cannot be passed to maux sh", a)
	}
	return "'" + a + "'", nil
}

const dtDir = "TMP/DT" // maux /tmp/dt

// Capture-budget constants. dtKeyDelayFrames mirrors the A2_KEY_DELAY value
// typed into the harness (see the emu.Options Env below), so the automatic
// budget can include the keyboard startup delay; dtBaseFrames and
// dtPerCaseFrames are the pre-existing post-input allowance. Keeping them in
// one place stops the budget and the harness delay from drifting apart.
const (
	dtKeyDelayFrames = 1200
	dtBaseFrames     = 900
	dtPerCaseFrames  = 240
)

// difftestFrames returns the capture frame budget. An explicit manifest
// budget (spec.Frames) is authoritative; otherwise the default includes the
// keyboard startup delay plus the base and per-case post-input allowance, so
// a short/filtered suite still gets usable execution time after the guest
// script starts.
func difftestFrames(explicit, ncases int) int {
	if explicit != 0 {
		return explicit
	}
	return dtKeyDelayFrames + dtBaseFrames + dtPerCaseFrames*ncases
}

// resolveGuestImage picks the guest disk image for a run: an explicit
// -image override is used verbatim (absolute as-is; relative resolves from
// the caller's working directory), otherwise the suite's image resolves
// under the repo root as before.
func resolveGuestImage(specImage, override string) string {
	if override != "" {
		return override
	}
	return p(specImage)
}

// difftestImageLabel is the image path recorded in the report (JSON "image"
// and the Markdown "Image:" header): the effective -image override when one
// is given, otherwise the suite's declared image verbatim so default reports
// stay byte-identical.
func difftestImageLabel(specImage, override string) string {
	if override != "" {
		return override
	}
	return specImage
}

func runDifftest(specPath, reportPath, imageOverride, mdOut string) int {
	raw, err := os.ReadFile(specPath)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 2
	}
	var spec dtSpec
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&spec); err != nil {
		fmt.Fprintf(os.Stderr, "%s: %v\n", specPath, err)
		return 2
	}
	if reportPath == "" {
		reportPath = p("build", "reports", "difftest-"+spec.Suite+".json")
	}
	rep := dtReport{Suite: spec.Suite, Image: difftestImageLabel(spec.Image, imageOverride), When: time.Now().UTC().Format(time.RFC3339),
		Reference: map[string]string{}, Counts: map[string]int{}}
	for _, c := range spec.Ref {
		name := spec.RefPrefix + c
		if _, err := exec.LookPath(name); err != nil {
			name = c // not under the prefix (grep, sed: not coreutils)
		}
		out, _ := exec.Command(name, "--version").Output()
		rep.Reference[name] = strings.SplitN(string(out), "\n", 2)[0]
	}

	work := p("build", "difftest", spec.Suite)
	os.RemoveAll(work)
	if err := os.MkdirAll(work, 0o755); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 2
	}
	img := filepath.Join(work, "in.po")
	if err := copyFile(resolveGuestImage(spec.Image, imageOverride), img); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 2
	}

	// Fixtures, script and Linux reference runs.
	var script strings.Builder
	results := make([]dtResult, len(spec.Cases))
	acx := func(args ...string) error {
		out, err := exec.Command(p("toolchains", ".install", "bin", "acx"), args...).CombinedOutput()
		if err != nil {
			return fmt.Errorf("acx %s: %v: %s", strings.Join(args, " "), err, out)
		}
		return nil
	}
	if err := acx("mkdir", "-d", img, dtDir); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 2
	}
	for i, c := range spec.Cases {
		r := &results[i]
		r.Name, r.Args, r.Known = c.Name, c.Args, c.Known
		if err := dtPrepare(c, i, img, work, acx, &script); err != nil {
			r.Verdict, r.Error = "ERROR", err.Error()
			continue
		}
		if c.RefArgs == nil && spec.RefPrefix != "" {
			c.RefArgs = append([]string{spec.RefPrefix + c.Args[0]}, c.Args[1:]...)
		}
		r.Linux, err = dtLinux(c, filepath.Join(work, "linux", fmt.Sprintf("c%d", i)))
		if err != nil {
			r.Verdict, r.Error = "ERROR", err.Error()
		}
	}
	script.WriteString("cd /tmp\necho DIFFTEST-DONE\n")
	sp := filepath.Join(work, "run.sh")
	os.WriteFile(sp, []byte(script.String()), 0o644)
	if err := acx("import", "-d", img, "--text", "-t", "TXT", "--dir="+dtDir, "-n", "RUN", sp); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 2
	}

	frames := difftestFrames(spec.Frames, len(spec.Cases))
	ctx, cancel := context.WithTimeout(context.Background(), time.Duration(frames/60+300)*time.Second)
	defer cancel()
	out := filepath.Join(work, "emu")
	res, err := emu.Run(ctx, emu.Options{Root: root, Image: img, OutDir: out, Frames: frames,
		Keys: "sh /tmp/dt/run\r", Env: []string{"A2_CAPS=off", fmt.Sprintf("A2_KEY_DELAY=%d", dtKeyDelayFrames)}})
	if err != nil {
		fmt.Fprintln(os.Stderr, "emulator:", err)
		return 2
	}
	if !strings.Contains(res.ScreenText(), "DIFFTEST-DONE") {
		fmt.Fprintf(os.Stderr, "maux run did not finish in %d frames (screen in %s)\n", frames, out)
		return 2
	}
	disk, err := os.ReadFile(filepath.Join(out, "disk.hdv"))
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 2
	}
	pim := &prodos.Image{Data: disk}
	ents, err := pim.Walk()
	if err != nil {
		fmt.Fprintln(os.Stderr, "reading maux results:", err)
		return 2
	}

	for i, c := range spec.Cases {
		r := &results[i]
		if r.Verdict == "ERROR" {
			rep.Counts["ERROR"]++
			continue
		}
		r.Maux, err = dtMaux(pim, ents, i)
		if err != nil {
			r.Verdict, r.Error = "ERROR", err.Error()
			rep.Counts["ERROR"]++
			continue
		}
		r.Mismatches = dtCompare(c, r.Maux, r.Linux)
		switch {
		case len(r.Mismatches) == 0 && c.Known != "":
			r.Verdict = "FIXED"
		case len(r.Mismatches) == 0:
			r.Verdict = "PASS"
		case c.Known != "":
			r.Verdict = "KNOWN"
		default:
			r.Verdict = "FAIL"
		}
		rep.Counts[r.Verdict]++
	}
	rep.Results = results

	for _, r := range results {
		fmt.Printf("%-6s %-24s %s\n", r.Verdict, r.Name, strings.Join(append(r.Mismatches, r.Error), "; "))
	}
	keys := make([]string, 0, len(rep.Counts))
	for k := range rep.Counts {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	var sum []string
	for _, k := range keys {
		sum = append(sum, fmt.Sprintf("%s %d", k, rep.Counts[k]))
	}
	fmt.Printf("%s: %s (report %s)\n", spec.Suite, strings.Join(sum, ", "), reportPath)
	b, _ := json.MarshalIndent(rep, "", "  ")
	os.MkdirAll(filepath.Dir(reportPath), 0o755)
	os.WriteFile(reportPath, append(b, '\n'), 0o644)
	if err := maybeWriteDifftestMarkdown(mdOut, &rep); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 2
	}
	if rep.Counts["FAIL"] > 0 || rep.Counts["ERROR"] > 0 {
		return 1
	}
	return 0
}

// difftestMarkdown renders the human-readable result table (the same
// verdicts printed to stdout) as Markdown.
func difftestMarkdown(rep *dtReport) string {
	var sb strings.Builder
	fmt.Fprintf(&sb, "# difftest %s\n\nImage: `%s` · run %s\n\n", rep.Suite, rep.Image, rep.When)
	keys := make([]string, 0, len(rep.Counts))
	for k := range rep.Counts {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	var sum []string
	for _, k := range keys {
		sum = append(sum, fmt.Sprintf("%s %d", k, rep.Counts[k]))
	}
	fmt.Fprintf(&sb, "Result: %s\n\n| case | args | verdict | detail |\n|---|---|---|---|\n", strings.Join(sum, ", "))
	for _, r := range rep.Results {
		detail := strings.ReplaceAll(strings.Join(append(r.Mismatches, r.Error), "; "), "|", "\\|")
		fmt.Fprintf(&sb, "| %s | `%s` | %s | %s |\n", r.Name, strings.Join(r.Args, " "), r.Verdict, detail)
	}
	return sb.String()
}

// maybeWriteDifftestMarkdown writes the Markdown summary to mdOut, creating
// parent directories. An empty mdOut is a no-op that writes nothing.
func maybeWriteDifftestMarkdown(mdOut string, rep *dtReport) error {
	if mdOut == "" {
		return nil
	}
	if err := os.MkdirAll(filepath.Dir(mdOut), 0o755); err != nil {
		return err
	}
	return os.WriteFile(mdOut, []byte(difftestMarkdown(rep)), 0o644)
}

func dtPrepare(c dtCase, i int, img, work string, acx func(...string) error, script *strings.Builder) error {
	if len(c.Args) == 0 {
		return errors.New("no args")
	}
	dir := fmt.Sprintf("%s/C%d", dtDir, i)
	if err := acx("mkdir", "-d", img, dir); err != nil {
		return err
	}
	local := filepath.Join(work, "fixtures", fmt.Sprintf("c%d", i))
	os.MkdirAll(local, 0o755)
	names := make([]string, 0, len(c.Files))
	for n := range c.Files {
		names = append(names, n)
	}
	sort.Strings(names)
	put := func(name string, ct dtContent) error {
		b, err := ct.bytes()
		if err != nil {
			return err
		}
		b, err = mauxEncode(b, c.Input)
		if err != nil {
			return err
		}
		f := filepath.Join(local, name)
		if err := os.WriteFile(f, b, 0o644); err != nil {
			return err
		}
		return acx("import", "-d", img, "--raw", "-t", "TXT", "--dir="+dir, "-n", name, f)
	}
	for _, n := range names {
		if !prodosName.MatchString(n) || strings.HasPrefix(strings.ToUpper(n), "ZZ") {
			return fmt.Errorf("fixture name %q is not a legal ProDOS name (or uses the harness's ZZ prefix)", n)
		}
		if err := put(n, c.Files[n]); err != nil {
			return err
		}
	}
	stdin := "/dev/null"
	if c.Stdin != nil {
		if err := put("ZZIN", *c.Stdin); err != nil {
			return err
		}
		stdin = "ZZIN"
	}
	words := make([]string, len(c.Args))
	for k, a := range c.Args {
		w, err := shWord(a)
		if err != nil {
			return err
		}
		words[k] = w
	}
	fmt.Fprintf(script, "cd /tmp/dt/c%d\n%s < %s > ZZOUT 2> ZZERR\necho $? > ZZRC\n", i, strings.Join(words, " "), stdin)
	return nil
}

func dtLinux(c dtCase, dir string) (*dtSide, error) {
	os.RemoveAll(dir)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return nil, err
	}
	for n, ct := range c.Files {
		b, err := ct.bytes()
		if err != nil {
			return nil, err
		}
		if err := os.WriteFile(filepath.Join(dir, n), b, 0o644); err != nil {
			return nil, err
		}
	}
	args := c.RefArgs
	if args == nil {
		args = c.Args
	}
	cmd := exec.Command(args[0], args[1:]...)
	cmd.Dir = dir
	cmd.Env = []string{"LC_ALL=C", "PATH=/usr/bin:/bin"}
	var so, se bytes.Buffer
	cmd.Stdout, cmd.Stderr = &so, &se
	if c.Stdin != nil {
		b, _ := c.Stdin.bytes()
		cmd.Stdin = bytes.NewReader(b)
	}
	s := &dtSide{}
	if err := cmd.Run(); err != nil {
		var ee *exec.ExitError
		if !errors.As(err, &ee) {
			return nil, fmt.Errorf("reference %s: %v", args[0], err)
		}
		s.Status = ee.ExitCode()
	}
	s.Stdout, s.Stderr = so.String(), se.String()
	s.filesBytes = map[string][]byte{}
	ds, _ := os.ReadDir(dir)
	for _, d := range ds {
		if d.Type().IsRegular() {
			b, _ := os.ReadFile(filepath.Join(dir, d.Name()))
			s.filesBytes[strings.ToLower(d.Name())] = b
		}
	}
	s.Files = summarize(s.filesBytes)
	return s, nil
}

func mauxEncode(b []byte, mode string) ([]byte, error) {
	switch mode {
	case "", "raw":
		return b, nil
	case "cr", "hicr":
		o := make([]byte, len(b))
		for i, c := range b {
			if c == '\n' {
				c = '\r'
			}
			if mode == "hicr" {
				c |= 0x80
			}
			o[i] = c
		}
		return o, nil
	}
	return nil, fmt.Errorf("input encoding %q", mode)
}

// mauxFileDiffers: with maux-text input declared, a file maux left behind
// is compared after the same all-high-bit decode as stdout (mixed bytes
// count as a difference).
func mauxFileDiffers(m, l []byte) bool {
	t, enc := mauxText(m)
	return enc == "mixed" || t != string(l)
}

func fieldsEqual(a, b string) bool {
	al, bl := strings.Split(strings.TrimRight(a, "\n"), "\n"), strings.Split(strings.TrimRight(b, "\n"), "\n")
	if len(al) != len(bl) {
		return false
	}
	for i := range al {
		if strings.Join(strings.Fields(al[i]), " ") != strings.Join(strings.Fields(bl[i]), " ") {
			return false
		}
	}
	return true
}

// mauxText decodes what a maux program wrote through the SDK's text
// convention (bit 7 set, $8D line ends). Bytes without bit 7 mean the
// output was not text; a mixture is reported, never repaired.
func mauxText(b []byte) (string, string) {
	if len(b) == 0 {
		return "", "empty"
	}
	hi := 0
	for _, c := range b {
		if c >= 0x80 {
			hi++
		}
	}
	switch hi {
	case len(b):
		o := make([]byte, len(b))
		for i, c := range b {
			c &= 0x7F
			if c == '\r' {
				c = '\n'
			}
			o[i] = c
		}
		return string(o), "maux-text"
	case 0:
		return string(b), "raw"
	}
	return string(b), "mixed"
}

func dtMaux(im *prodos.Image, ents []prodos.Entry, i int) (*dtSide, error) {
	prefix := fmt.Sprintf("%s/C%d/", dtDir, i)
	s := &dtSide{filesBytes: map[string][]byte{}}
	var sawRC bool
	for _, e := range ents {
		if !strings.HasPrefix(e.Path, prefix) || strings.Contains(e.Path[len(prefix):], "/") {
			continue
		}
		if !dtIsPlainFile(e) {
			// A case's temp directory can itself hold a directory (mktemp
			// -d). dtLinux records only regular files; skip the entry the
			// same way instead of trying to ReadFile it and erroring the
			// whole case out with "storage type 13 is not a plain file".
			continue
		}
		b, err := im.ReadFile(e)
		if err != nil {
			return nil, err
		}
		switch e.Name {
		case "ZZIN":
		case "ZZOUT":
			s.Stdout, s.StdoutEnc = mauxText(b)
		case "ZZERR":
			s.Stderr, _ = mauxText(b)
		case "ZZRC":
			t, _ := mauxText(b)
			n, err := strconv.Atoi(strings.TrimSpace(t))
			if err != nil {
				return nil, fmt.Errorf("exit status file %q", t)
			}
			s.Status, sawRC = n, true
		default:
			s.filesBytes[strings.ToLower(e.CaseName)] = b
		}
	}
	if !sawRC {
		return nil, errors.New("no exit status: the command did not run")
	}
	s.Files = summarize(s.filesBytes)
	return s, nil
}

// dtIsPlainFile reports whether a walked ProDOS entry is a plain file whose
// data fork ReadFile can return (seedling/sapling/tree). Directories
// (StorageSubdir, $0D) and any other storage type are not files and are
// skipped, matching dtLinux's d.Type().IsRegular() filter on the host side.
func dtIsPlainFile(e prodos.Entry) bool {
	switch e.StorageType {
	case prodos.StorageSeedling, prodos.StorageSapling, prodos.StorageTree:
		return true
	}
	return false
}

func summarize(m map[string][]byte) map[string]string {
	o := map[string]string{}
	for n, b := range m {
		if len(b) <= 64 {
			o[n] = fmt.Sprintf("%d bytes %q", len(b), b)
		} else {
			o[n] = fmt.Sprintf("%d bytes", len(b))
		}
	}
	return o
}

func dtCompare(c dtCase, m, l *dtSide) []string {
	var bad []string
	if m.StdoutEnc == "mixed" {
		bad = append(bad, "maux stdout mixes maux text and raw bytes")
	}
	if same := m.Stdout == l.Stdout || (c.Stdout == "fields" && fieldsEqual(m.Stdout, l.Stdout)); !same {
		bad = append(bad, fmt.Sprintf("stdout: maux %q, linux %q", clip(m.Stdout), clip(l.Stdout)))
	}
	if m.Status != l.Status {
		bad = append(bad, fmt.Sprintf("status: maux %d, linux %d", m.Status, l.Status))
	}
	switch c.Stderr {
	case "exact":
		if m.Stderr != l.Stderr {
			bad = append(bad, fmt.Sprintf("stderr: maux %q, linux %q", clip(m.Stderr), clip(l.Stderr)))
		}
	case "ignore":
	default:
		if (m.Stderr == "") != (l.Stderr == "") {
			bad = append(bad, fmt.Sprintf("stderr presence: maux %q, linux %q", clip(m.Stderr), clip(l.Stderr)))
		}
	}
	names := map[string]bool{}
	for n := range m.filesBytes {
		names[n] = true
	}
	for n := range l.filesBytes {
		names[n] = true
	}
	for n := range names {
		mb, mok := m.filesBytes[n]
		lb, lok := l.filesBytes[n]
		switch {
		case !mok:
			bad = append(bad, "file "+n+": missing on maux")
		case !lok:
			bad = append(bad, "file "+n+": only on maux")
		case c.Input == "hicr" && mauxFileDiffers(mb, lb):
			bad = append(bad, fmt.Sprintf("file %s: contents differ (maux text decoded)", n))
		case c.Input != "hicr" && !bytes.Equal(mb, lb):
			bad = append(bad, fmt.Sprintf("file %s: contents differ (maux %d bytes, linux %d)", n, len(mb), len(lb)))
		}
	}
	sort.Strings(bad)
	return bad
}

func clip(s string) string {
	if len(s) > 160 {
		return s[:160] + "..."
	}
	return s
}

func copyFile(src, dst string) error {
	b, err := os.ReadFile(src)
	if err != nil {
		return err
	}
	return os.WriteFile(dst, b, 0o644)
}
