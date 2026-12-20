package fujinet

import (
	"context"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

// A non-200 response is an error even without an <li> error page.
func TestNon200IsError(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		http.Error(w, "boom", http.StatusInternalServerError)
	}))
	defer srv.Close()
	c := New(srv.URL)
	if _, err := c.SetHost(context.Background(), 0, "h"); err == nil || !strings.Contains(err.Error(), "500") {
		t.Fatalf("err %v, want mention of 500", err)
	}
}

// The firmware can answer 200 yet report a different host slot; the
// client must verify the slot actually took the requested hostname.
func TestSetHostMismatchDetected(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		fmt.Fprintln(w, "someone-else") // slot 0 never took our value
	}))
	defer srv.Close()
	c := New(srv.URL)
	hosts, err := c.SetHost(context.Background(), 0, "mine")
	if err == nil {
		t.Fatal("expected mismatch error, got nil")
	}
	if len(hosts) != 1 || hosts[0] != "someone-else" {
		t.Fatalf("hosts %q, want the reported [someone-else]", hosts)
	}
}

// Out-of-range slots are rejected client-side, before any request.
func TestSetHostRangeCheckedLocally(t *testing.T) {
	f := NewFake()
	srv := httptest.NewServer(f)
	defer srv.Close()
	c := New(srv.URL)
	for _, slot := range []int{-1, 8, 99} {
		if _, err := c.SetHost(context.Background(), slot, "x"); err == nil {
			t.Fatalf("slot %d accepted", slot)
		}
	}
	if len(f.Calls) != 0 {
		t.Fatalf("requests sent for invalid slots: %v", f.Calls)
	}
}

// Write mounts use mode=2, and paths needing URL escaping survive intact.
func TestMountWriteModeAndEscaping(t *testing.T) {
	f := NewFake()
	srv := httptest.NewServer(f)
	defer srv.Close()
	c := New(srv.URL + "/") // trailing slash must be trimmed by New
	ctx := context.Background()
	if _, err := c.SetHost(ctx, 1, "tnfs-host:16384"); err != nil {
		t.Fatal(err)
	}
	path := "/images/my disk & backup.po"
	if err := c.Mount(ctx, 1, 2, path, true); err != nil {
		t.Fatal(err)
	}
	m, ok := f.Slots[2]
	if !ok || !m.Write || m.Path != path || m.HostSlot != 1 {
		t.Fatalf("mounted %+v ok=%v, want path %q write=true hostslot=1", m, ok, path)
	}
	if err := c.Eject(ctx, 2); err != nil {
		t.Fatal(err)
	}
	if _, ok := f.Slots[2]; ok {
		t.Fatal("slot 2 not ejected")
	}
}

// A 200 error page with several <li> items surfaces all of them.
func TestMultiItemErrorPage(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		fmt.Fprint(w, "<ul><li>first problem</li><li>second problem</li></ul>")
	}))
	defer srv.Close()
	c := New(srv.URL)
	err := c.Mount(context.Background(), 0, 0, "/x.po", false)
	if err == nil || !strings.Contains(err.Error(), "first problem") || !strings.Contains(err.Error(), "second problem") {
		t.Fatalf("err %v, want both messages", err)
	}
}
