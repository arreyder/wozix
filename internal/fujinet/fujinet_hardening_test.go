package fujinet

import (
	"context"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

// A2-2483: local validation must fail closed before any HTTP request.

func TestHardeningValidationSendsNothing(t *testing.T) {
	hits := 0
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		hits++
		w.WriteHeader(http.StatusOK)
	}))
	defer srv.Close()
	c := New(srv.URL)
	ctx := context.Background()

	if _, err := c.SetHost(ctx, 1, ""); err == nil || !strings.Contains(err.Error(), "empty") {
		t.Fatalf("SetHost empty hostname err = %v", err)
	}
	if _, err := c.SetHost(ctx, 1, "  "); err == nil {
		t.Fatal("SetHost blank hostname succeeded")
	}
	if err := c.Mount(ctx, 0, 0, "", false); err == nil || !strings.Contains(err.Error(), "empty") {
		t.Fatalf("Mount empty path err = %v", err)
	}
	if err := c.Mount(ctx, 0, 0, "  ", false); err == nil {
		t.Fatal("Mount blank path succeeded")
	}
	if err := c.Mount(ctx, 0, 0, "/a\x00b", false); err == nil || !strings.Contains(err.Error(), "NUL") {
		t.Fatalf("Mount NUL path err = %v", err)
	}
	var nilClient *Client
	if err := nilClient.Eject(ctx, 0); err == nil {
		t.Fatal("nil client Eject succeeded")
	}
	if err := (&Client{Base: srv.URL}).Eject(ctx, 0); err == nil {
		t.Fatal("client without HTTP client Eject succeeded")
	}
	if err := New("").Eject(ctx, 0); err == nil {
		t.Fatal("empty base Eject succeeded")
	}
	if hits != 0 {
		t.Fatalf("validation failures sent %d HTTP requests, want 0", hits)
	}
}
