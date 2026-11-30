package fujinet

import (
	"context"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestHostMountEject(t *testing.T) {
	f := NewFake()
	srv := httptest.NewServer(f)
	defer srv.Close()
	c := New(srv.URL)
	ctx := context.Background()

	// mounting before the host slot is set fails the way the firmware does
	if err := c.Mount(ctx, 3, 0, "/images/dev/abc/DEV.po", false); err == nil || !strings.Contains(err.Error(), "Could not mount host slot 3") {
		t.Fatalf("expected host-slot error, got %v", err)
	}
	hosts, err := c.SetHost(ctx, 3, "203.0.113.10:16384")
	if err != nil || hosts[3] != "203.0.113.10:16384" {
		t.Fatalf("set host: %v %q", err, hosts)
	}
	if err := c.Mount(ctx, 3, 0, "/images/dev/abc/DEV.po", false); err != nil {
		t.Fatal(err)
	}
	if m := f.Slots[0]; m.Path != "/images/dev/abc/DEV.po" || m.Write || m.HostSlot != 3 {
		t.Fatalf("mounted %+v", m)
	}
	if err := c.Mount(ctx, 3, 10, "/x.po", false); err == nil || !strings.Contains(err.Error(), "deviceslot") {
		t.Fatalf("bad device slot accepted: %v", err)
	}
	if err := c.Eject(ctx, 0); err != nil {
		t.Fatal(err)
	}
	if _, ok := f.Slots[0]; ok {
		t.Fatal("slot not ejected")
	}
	if _, err := c.SetHost(ctx, 8, "x"); err == nil {
		t.Fatal("host slot 8 accepted")
	}
}
