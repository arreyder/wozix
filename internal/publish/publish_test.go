package publish

import (
	"os"
	"path/filepath"
	"testing"
)

func TestPublishImmutableAndIdempotent(t *testing.T) {
	root := t.TempDir()
	src := filepath.Join(t.TempDir(), "dev.po")
	os.WriteFile(src, []byte("version one"), 0o644)

	e1, err := Publish(root, src)
	if err != nil {
		t.Fatal(err)
	}
	again, err := Publish(root, src)
	if err != nil || again.ID != e1.ID || !again.PublishedAt.Equal(e1.PublishedAt) {
		t.Fatalf("republish not idempotent: %+v %v", again, err)
	}
	st, err := os.Stat(filepath.Join(root, e1.Path))
	if err != nil || st.Mode().Perm()&0o222 != 0 {
		t.Fatalf("published image must be read-only: %v %v", st.Mode(), err)
	}

	os.WriteFile(src, []byte("version two"), 0o644)
	e2, err := Publish(root, src)
	if err != nil || e2.ID == e1.ID {
		t.Fatalf("second version: %+v %v", e2, err)
	}
	// v1 still intact, latest points at v2.
	if b, _ := os.ReadFile(filepath.Join(root, e1.Path)); string(b) != "version one" {
		t.Fatal("old version modified")
	}
	if l, _ := os.Readlink(filepath.Join(root, "images", "dev", "latest")); l != e2.ID {
		t.Fatalf("latest -> %q want %q", l, e2.ID)
	}
	es, _ := List(root)
	if len(es) != 2 {
		t.Fatalf("index has %d versions", len(es))
	}
}
