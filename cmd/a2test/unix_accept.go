package main

// a2test unix-accept: end-to-end native Unix acceptance test suite running
// inside maux in headless MAME (65C02), compared against Linux /bin/sh + GNU
// utilities where semantics agree.

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"time"

	"apple2-lab/internal/emu"
	"apple2-lab/internal/prodos"
)

type uaCase struct {
	Name           string               `json:"name"`
	Category       string               `json:"category"`
	Script         string               `json:"script"`
	RefScript      string               `json:"ref_script,omitempty"`
	Files          map[string]dtContent `json:"files,omitempty"`
	Input          string               `json:"input,omitempty"` // hicr (default) or raw
	CompareLinux   bool                 `json:"compare_linux"`
	Stdout         string               `json:"stdout,omitempty"` // exact (default) or fields
	Stderr         string               `json:"stderr,omitempty"` // present (default), exact, ignore
	ExpectStatus   *int                 `json:"expect_status,omitempty"`
	ExpectStdout   *string              `json:"expect_stdout,omitempty"`
	ExpectContains []string             `json:"expect_contains,omitempty"`
	Known          string               `json:"known,omitempty"`
}

type uaSpec struct {
	Suite  string   `json:"suite"`
	Image  string   `json:"image"`
	Shell  string   `json:"shell"`
	Frames int      `json:"frames"`
	Cases  []uaCase `json:"cases"`
}

type uaResult struct {
	Name       string   `json:"name"`
	Category   string   `json:"category"`
	Verdict    string   `json:"verdict"` // PASS FAIL KNOWN FIXED ERROR
	Mismatches []string `json:"mismatches,omitempty"`
	Maux       *dtSide  `json:"maux,omitempty"`
	Linux      *dtSide  `json:"linux,omitempty"`
	Error      string   `json:"error,omitempty"`
}

type uaReport struct {
	Suite      string         `json:"suite"`
	Image      string         `json:"image"`
	Shell      string         `json:"shell"`
	GuestUname string         `json:"guest_uname"`
	When       string         `json:"when"`
	Counts     map[string]int `json:"counts"`
	Results    []uaResult     `json:"results"`
}

const uaDir = "TMP/UA"

func runUnixAccept(specPath, reportPath, shellOverride, diskOverride string) int {
	if specPath == "" {
		specPath = p("tests", "unix", "acceptance.json")
	}
	raw, err := os.ReadFile(specPath)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 2
	}
	var spec uaSpec
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&spec); err != nil {
		fmt.Fprintf(os.Stderr, "%s: %v\n", specPath, err)
		return 2
	}
	if shellOverride != "" {
		spec.Shell = shellOverride
	}
	if spec.Shell == "" {
		spec.Shell = "sh"
	}
	if diskOverride != "" {
		spec.Image = diskOverride
	}
	if reportPath == "" {
		reportPath = p("build", "reports", "unix-accept-"+spec.Suite+"-"+filepath.Base(spec.Shell)+".json")
	}

	work := p("build", "unix-accept", spec.Suite+"-"+filepath.Base(spec.Shell))
	os.RemoveAll(work)
	if err := os.MkdirAll(work, 0o755); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 2
	}
	img := filepath.Join(work, "in.po")
	if err := copyFile(p(spec.Image), img); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 2
	}

	acx := func(args ...string) error {
		out, err := exec.Command(p("toolchains", ".install", "bin", "acx"), args...).CombinedOutput()
		if err != nil {
			return fmt.Errorf("acx %s: %v: %s", strings.Join(args, " "), err, out)
		}
		return nil
	}
	if err := acx("mkdir", "-d", img, uaDir); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 2
	}

	var driver strings.Builder
	driver.WriteString("uname -a > /tmp/ua/ZZUNAME\n")
	results := make([]uaResult, len(spec.Cases))

	for i, c := range spec.Cases {
		r := &results[i]
		r.Name, r.Category = c.Name, c.Category
		dir := fmt.Sprintf("%s/C%d", uaDir, i)
		if err := acx("mkdir", "-d", img, dir); err != nil {
			r.Verdict, r.Error = "ERROR", err.Error()
			continue
		}
		local := filepath.Join(work, "fixtures", fmt.Sprintf("c%d", i))
		os.MkdirAll(local, 0o755)

		mode := c.Input
		if mode == "" {
			mode = "hicr"
		}
		names := make([]string, 0, len(c.Files))
		for n := range c.Files {
			names = append(names, n)
		}
		sort.Strings(names)
		prepErr := false
		for _, n := range names {
			if !prodosName.MatchString(n) || strings.HasPrefix(strings.ToUpper(n), "ZZ") {
				r.Verdict, r.Error = "ERROR", fmt.Sprintf("bad ProDOS fixture name %q", n)
				prepErr = true
				break
			}
			b, err := c.Files[n].bytes()
			if err != nil {
				r.Verdict, r.Error = "ERROR", err.Error()
				prepErr = true
				break
			}
			mb, err := mauxEncode(b, mode)
			if err != nil {
				r.Verdict, r.Error = "ERROR", err.Error()
				prepErr = true
				break
			}
			f := filepath.Join(local, n)
			if err := os.WriteFile(f, mb, 0o644); err != nil {
				r.Verdict, r.Error = "ERROR", err.Error()
				prepErr = true
				break
			}
			if err := acx("import", "-d", img, "--raw", "-t", "TXT", "--dir="+dir, "-n", n, f); err != nil {
				r.Verdict, r.Error = "ERROR", err.Error()
				prepErr = true
				break
			}
		}
		if prepErr {
			continue
		}

		// Import the case script as ZZSCR in maux high-bit CR format.
		scrFile := filepath.Join(local, "ZZSCR")
		if err := os.WriteFile(scrFile, []byte(c.Script), 0o644); err != nil {
			r.Verdict, r.Error = "ERROR", err.Error()
			continue
		}
		if err := acx("import", "-d", img, "--text", "-t", "TXT", "--dir="+dir, "-n", "ZZSCR", scrFile); err != nil {
			r.Verdict, r.Error = "ERROR", err.Error()
			continue
		}

		fmt.Fprintf(&driver, "cd /tmp/ua/c%d\n%s ZZSCR > ZZOUT 2> ZZERR\necho $? > ZZRC\n", i, spec.Shell)

		if c.CompareLinux {
			r.Linux, err = uaLinux(c, filepath.Join(work, "linux", fmt.Sprintf("c%d", i)))
			if err != nil {
				r.Verdict, r.Error = "ERROR", err.Error()
			}
		}
	}
	driver.WriteString("cd /tmp\necho UNIX-ACCEPT-DONE\n")

	sp := filepath.Join(work, "driver.sh")
	os.WriteFile(sp, []byte(driver.String()), 0o644)
	if err := acx("import", "-d", img, "--text", "-t", "TXT", "--dir="+uaDir, "-n", "RUN", sp); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 2
	}

	frames := spec.Frames
	if frames == 0 {
		frames = 2400 + 600*len(spec.Cases)
	}
	ctx, cancel := context.WithTimeout(context.Background(), time.Duration(frames/60+420)*time.Second)
	defer cancel()
	emuOut := filepath.Join(work, "emu")
	res, err := emu.Run(ctx, emu.Options{
		Root: root, Image: img, OutDir: emuOut, Frames: frames,
		Keys: "sh /tmp/ua/run\r",
		Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200"},
	})
	if err != nil {
		fmt.Fprintln(os.Stderr, "emulator:", err)
		return 2
	}
	if !strings.Contains(res.ScreenText(), "UNIX-ACCEPT-DONE") {
		fmt.Fprintf(os.Stderr, "maux unix-accept did not finish in %d frames (screen in %s)\n", frames, emuOut)
		fmt.Fprintln(os.Stderr, res.ScreenText())
		return 2
	}

	disk, err := os.ReadFile(filepath.Join(emuOut, "disk.hdv"))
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

	var guestUname string
	for _, e := range ents {
		if e.Path == uaDir+"/ZZUNAME" {
			if b, err := pim.ReadFile(e); err == nil {
				t, _ := mauxText(b)
				guestUname = strings.TrimSpace(t)
			}
		}
	}
	if !strings.Contains(guestUname, "65c02") {
		fmt.Fprintf(os.Stderr, "guest 65C02 execution proof missing (uname=%q)\n", guestUname)
		return 2
	}

	rep := uaReport{
		Suite: spec.Suite, Image: spec.Image, Shell: spec.Shell,
		GuestUname: guestUname, When: time.Now().UTC().Format(time.RFC3339),
		Counts: map[string]int{},
	}

	for i, c := range spec.Cases {
		r := &results[i]
		if r.Verdict == "ERROR" {
			rep.Counts["ERROR"]++
			continue
		}
		r.Maux, err = uaMaux(pim, ents, i)
		if err != nil {
			r.Verdict, r.Error = "ERROR", err.Error()
			rep.Counts["ERROR"]++
			continue
		}
		r.Mismatches = uaCompare(c, r.Maux, r.Linux)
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

	fmt.Printf("guest: %s (shell=%s, image=%s)\n", guestUname, spec.Shell, spec.Image)
	for _, r := range results {
		fmt.Printf("%-6s %-26s %-12s %s\n", r.Verdict, r.Name, r.Category, strings.Join(append(r.Mismatches, r.Error), "; "))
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
	fmt.Printf("unix-accept(%s): %s (report %s)\n", spec.Suite, strings.Join(sum, ", "), reportPath)
	b, _ := json.MarshalIndent(rep, "", "  ")
	os.MkdirAll(filepath.Dir(reportPath), 0o755)
	os.WriteFile(reportPath, append(b, '\n'), 0o644)
	if rep.Counts["FAIL"] > 0 || rep.Counts["ERROR"] > 0 {
		return 1
	}
	return 0
}

func uaLinux(c uaCase, dir string) (*dtSide, error) {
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
	scr := c.Script
	if c.RefScript != "" {
		scr = c.RefScript
	}
	scrPath := filepath.Join(dir, "ZZSCR")
	if err := os.WriteFile(scrPath, []byte(scr), 0o644); err != nil {
		return nil, err
	}
	cmd := exec.Command("/bin/sh", "ZZSCR")
	cmd.Dir = dir
	cmd.Env = []string{"LC_ALL=C", "PATH=/usr/bin:/bin"}
	var so, se bytes.Buffer
	cmd.Stdout, cmd.Stderr = &so, &se
	s := &dtSide{}
	if err := cmd.Run(); err != nil {
		var ee *exec.ExitError
		if !errors.As(err, &ee) {
			return nil, fmt.Errorf("linux /bin/sh: %v", err)
		}
		s.Status = ee.ExitCode()
	}
	s.Stdout, s.Stderr = so.String(), se.String()
	s.filesBytes = map[string][]byte{}
	ds, _ := os.ReadDir(dir)
	for _, d := range ds {
		if d.Type().IsRegular() && !strings.HasPrefix(strings.ToUpper(d.Name()), "ZZ") {
			b, _ := os.ReadFile(filepath.Join(dir, d.Name()))
			s.filesBytes[strings.ToLower(d.Name())] = b
		}
	}
	s.Files = summarize(s.filesBytes)
	return s, nil
}

func uaMaux(im *prodos.Image, ents []prodos.Entry, i int) (*dtSide, error) {
	prefix := fmt.Sprintf("%s/C%d/", uaDir, i)
	s := &dtSide{filesBytes: map[string][]byte{}}
	var sawRC bool
	for _, e := range ents {
		if !strings.HasPrefix(e.Path, prefix) || strings.Contains(e.Path[len(prefix):], "/") || e.StorageType == 0x0D || e.StorageType == 0x0F {
			continue
		}
		b, err := im.ReadFile(e)
		if err != nil {
			return nil, err
		}
		switch e.Name {
		case "ZZSCR":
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
		return nil, errors.New("no exit status: case did not run")
	}
	s.Files = summarize(s.filesBytes)
	return s, nil
}

func uaCompare(c uaCase, m, l *dtSide) []string {
	var bad []string
	if m.StdoutEnc == "mixed" {
		bad = append(bad, "maux stdout mixes maux text and raw bytes")
	}
	if c.CompareLinux && l != nil {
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
		mode := c.Input
		if mode == "" {
			mode = "hicr"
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
			case mode == "hicr" && mauxFileDiffers(mb, lb):
				bad = append(bad, fmt.Sprintf("file %s: contents differ (maux text decoded)", n))
			case mode != "hicr" && !bytes.Equal(mb, lb):
				bad = append(bad, fmt.Sprintf("file %s: contents differ (maux %d bytes, linux %d)", n, len(mb), len(lb)))
			}
		}
	} else {
		if c.ExpectStatus != nil && m.Status != *c.ExpectStatus {
			bad = append(bad, fmt.Sprintf("status: got %d, want %d", m.Status, *c.ExpectStatus))
		}
		if c.ExpectStdout != nil {
			want := *c.ExpectStdout
			if !(m.Stdout == want || (c.Stdout == "fields" && fieldsEqual(m.Stdout, want))) {
				bad = append(bad, fmt.Sprintf("stdout: got %q, want %q", clip(m.Stdout), clip(want)))
			}
		}
		for _, sub := range c.ExpectContains {
			if !strings.Contains(m.Stdout, sub) {
				bad = append(bad, fmt.Sprintf("stdout missing %q (got %q)", sub, clip(m.Stdout)))
			}
		}
	}
	sort.Strings(bad)
	return bad
}
