package main

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func writeTrace(t *testing.T, name, body string) string {
	t.Helper()
	p := filepath.Join(t.TempDir(), name)
	if err := os.WriteFile(p, []byte(body), 0o600); err != nil {
		t.Fatal(err)
	}
	return p
}

const snap5 = "@S lcbank2=0 lcram=1 ramrd=1 ramwrt=1 intcx=0 altzp=1 slotc3=0 store80=0 page2=0 hires=0 rwbank=5\n"
const snap4 = "@S lcbank2=0 lcram=1 ramrd=1 ramwrt=1 intcx=0 altzp=1 slotc3=0 store80=0 page2=0 hires=0 rwbank=4\n"
const evt = "@R 31452876 C08B A0\n"

// The observed entry bank scopes the wildcard; later snapshots don't move it.
func TestEntryBankCtxObserved(t *testing.T) {
	p := writeTrace(t, "t.tsv", snap5+evt+snap4+evt)
	got, err := entryBankCtx(p)
	if err != nil {
		t.Fatal(err)
	}
	if got != "aux.b05" {
		t.Fatalf("got %s, want aux.b05", got)
	}
}

// The same address in two banks resolves to the entry bank, not the later one.
func TestEntryBankCtxFirstSnapshotWins(t *testing.T) {
	p := writeTrace(t, "t.tsv", snap4+evt+snap5+evt)
	got, err := entryBankCtx(p)
	if err != nil {
		t.Fatal(err)
	}
	if got != "aux.b04" {
		t.Fatalf("got %s, want aux.b04 (initial snapshot)", got)
	}
}

func TestEntryBankCtxMissing(t *testing.T) {
	p := writeTrace(t, "t.tsv", evt)
	if _, err := entryBankCtx(p); err == nil || !strings.Contains(err.Error(), "no entry snapshot") {
		t.Fatalf("want no-entry-snapshot error, got %v", err)
	}
}

func TestEntryBankCtxBadValue(t *testing.T) {
	p := writeTrace(t, "t.tsv", "@S rwbank=ZZ\n")
	if _, err := entryBankCtx(p); err == nil || !strings.Contains(err.Error(), "bad entry snapshot") {
		t.Fatalf("want bad-snapshot error, got %v", err)
	}
}

func TestEntryBankCtxNoField(t *testing.T) {
	p := writeTrace(t, "t.tsv", "@S lcbank2=0 lcram=1\n")
	if _, err := entryBankCtx(p); err == nil || !strings.Contains(err.Error(), "no rwbank") {
		t.Fatalf("want missing-field error, got %v", err)
	}
}

// The idle bank is unsuitable: binding app symbols there would look scoped
// while pointing at no app code.
func TestEntryBankCtxIdle(t *testing.T) {
	p := writeTrace(t, "t.tsv", "@S lcbank2=0 lcram=1 ramrd=1 ramwrt=1 intcx=0 altzp=1 slotc3=0 store80=0 page2=0 hires=0 rwbank=2\n")
	if _, err := entryBankCtx(p); err == nil || !strings.Contains(err.Error(), "idle bank") {
		t.Fatalf("want idle-bank error, got %v", err)
	}
}

func TestEntryBankCtxMissingFile(t *testing.T) {
	if _, err := entryBankCtx(filepath.Join(t.TempDir(), "absent.tsv")); err == nil {
		t.Fatal("want open error")
	}
}
