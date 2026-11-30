package romset

import (
	"archive/zip"
	"bytes"
	"context"
	"crypto/sha1"
	"encoding/hex"
	"fmt"
	"hash/crc32"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"testing"
)

func identity(name string, data []byte) ROM {
	s := sha1.Sum(data)
	return ROM{Name: name, Sets: []string{"testset"}, Size: len(data),
		CRC32: fmt.Sprintf("%08x", crc32.ChecksumIEEE(data)), SHA1: hex.EncodeToString(s[:])}
}

func TestInstallFromZipOffsetAndPlaceholder(t *testing.T) {
	rom := bytes.Repeat([]byte{0xA9, 0x00, 0x60, 0xEA}, 64) // 256 bytes
	rmx := append(make([]byte, 512), rom...)                 // ROM at offset 512
	var zb bytes.Buffer
	zw := zip.NewWriter(&zb)
	w, _ := zw.Create("IMAGE1.RMX")
	w.Write(rmx)
	zw.Close()

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { w.Write(zb.Bytes()) }))
	defer srv.Close()

	r := identity("good.bin", rom)
	r.Sources = []Source{
		{Kind: "dump"}, // absent -> falls through
		{Kind: "zip", Vendor: "test", URL: srv.URL, SHA256: sumHex(zb.Bytes()), Member: "IMAGE1.RMX", Offset: 512},
	}
	ph := ROM{Name: "ph.bin", Sets: []string{"other"}, Size: 16, CRC32: "deadbeef", SHA1: "x", PlaceholderOK: true,
		Sources: []Source{{Kind: "placeholder"}}}
	bad := identity("bad.bin", rom)
	bad.Sources = []Source{{Kind: "zip", Vendor: "test", URL: srv.URL, SHA256: sumHex(zb.Bytes()), Member: "IMAGE1.RMX", Offset: 0}}

	root := t.TempDir()
	m := &Manifest{Schema: 1, ROMs: []ROM{r, ph, bad}}
	res := m.Install(context.Background(), Options{Root: root})
	want := map[string]string{"good.bin": StatusOK, "ph.bin": StatusPlaceholder, "bad.bin": StatusMismatch}
	for _, x := range res {
		if x.Status != want[x.Name] {
			t.Errorf("%s: status %s want %s (%s)", x.Name, x.Status, want[x.Name], x.Detail)
		}
	}
	got, err := os.ReadFile(filepath.Join(root, "mame", "testset", "good.bin"))
	if err != nil || !bytes.Equal(got, rom) {
		t.Fatalf("installed bytes wrong: %v", err)
	}
	if _, err := os.Stat(filepath.Join(root, "mame", "testset", "bad.bin")); err == nil {
		t.Fatal("mismatched ROM must not be installed")
	}

	// Offline re-install must succeed from the sha256 cache.
	srv.Close()
	res = (&Manifest{Schema: 1, ROMs: []ROM{r}}).Install(context.Background(), Options{Root: root, Offline: true})
	if res[0].Status != StatusOK {
		t.Fatalf("offline reinstall: %+v", res[0])
	}
}

func TestDownloadPinMismatchRejected(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { w.Write([]byte("tampered")) }))
	defer srv.Close()
	r := identity("x.bin", []byte("tampered"))
	r.Sources = []Source{{Kind: "url", URL: srv.URL, SHA256: sumHex([]byte("original"))}}
	res := (&Manifest{Schema: 1, ROMs: []ROM{r}}).Install(context.Background(), Options{Root: t.TempDir()})
	if res[0].Status != StatusMissing {
		t.Fatalf("expected missing on pin mismatch, got %+v", res[0])
	}
}

func TestIdentify(t *testing.T) {
	rom := bytes.Repeat([]byte{1, 2, 3, 4}, 64)
	m := &Manifest{ROMs: []ROM{identity("a.bin", rom)}}
	blob := append(append(make([]byte, 768), rom...), make([]byte, 256)...)
	got := m.Identify(blob)
	if len(got) != 1 || got[0].Offset != 768 {
		t.Fatalf("got %+v", got)
	}
}

func TestRealManifestParses(t *testing.T) {
	m, err := Load("../../roms/manifest.json")
	if err != nil {
		t.Fatal(err)
	}
	seen := map[string]bool{}
	for _, r := range m.ROMs {
		if seen[r.Name] {
			t.Errorf("duplicate %s", r.Name)
		}
		seen[r.Name] = true
		if len(r.CRC32) != 8 || len(r.SHA1) != 40 || r.Size == 0 || len(r.Sources) == 0 {
			t.Errorf("%s: incomplete identity", r.Name)
		}
		for _, s := range r.Sources {
			if (s.Kind == "url" || s.Kind == "zip") && len(s.SHA256) != 64 {
				t.Errorf("%s: download without sha256 pin", r.Name)
			}
		}
	}
}
