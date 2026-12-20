package fujinet

import (
	"context"
	"fmt"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strings"
	"sync"
	"testing"
	"time"
)

type recordedRequest struct {
	method string
	path   string
	query  url.Values
}

func newRecordingServer(t *testing.T, respond func(http.ResponseWriter, *http.Request)) (*httptest.Server, func() []recordedRequest) {
	t.Helper()
	var mu sync.Mutex
	var requests []recordedRequest
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		mu.Lock()
		requests = append(requests, recordedRequest{
			method: r.Method,
			path:   r.URL.Path,
			query:  r.URL.Query(),
		})
		mu.Unlock()
		respond(w, r)
	}))
	t.Cleanup(srv.Close)
	return srv, func() []recordedRequest {
		mu.Lock()
		defer mu.Unlock()
		out := make([]recordedRequest, len(requests))
		copy(out, requests)
		return out
	}
}

func writeHosts(w http.ResponseWriter, slot int, hostname string) {
	lines := make([]string, 8)
	for i := range lines {
		lines[i] = fmt.Sprintf("slot%d", i)
	}
	lines[slot] = hostname
	fmt.Fprintln(w, strings.Join(lines, "\n"))
}

func TestClientRequestsAndDefaults(t *testing.T) {
	srv, recorded := newRecordingServer(t, func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/hosts":
			slot := 0
			fmt.Sscanf(r.URL.Query().Get("hostslot"), "%d", &slot)
			writeHosts(w, slot, r.URL.Query().Get("hostname"))
		case "/mount", "/unmount":
			fmt.Fprint(w, `<html><head><meta http-equiv="refresh" content="0; url=/"></head></html>`)
		default:
			http.NotFound(w, r)
		}
	})

	c := New(srv.URL + "///")
	if c.Base != srv.URL {
		t.Fatalf("Base = %q, want trimmed %q", c.Base, srv.URL)
	}
	if c.HTTP == nil || c.HTTP.Timeout != 15*time.Second {
		t.Fatalf("HTTP timeout = %v, want 15s", c.HTTP)
	}

	ctx := context.Background()
	hosts, err := c.SetHost(ctx, 3, "203.0.113.10:16384")
	if err != nil {
		t.Fatalf("SetHost: %v", err)
	}
	if len(hosts) != 8 || hosts[3] != "203.0.113.10:16384" {
		t.Fatalf("unexpected hosts=%v err=%v", hosts, err)
	}
	if err := c.Mount(ctx, 3, 0, "/x.po", false); err != nil {
		t.Fatalf("Mount: %v", err)
	}
	if err := c.Eject(ctx, 0); err != nil {
		t.Fatalf("Eject: %v", err)
	}
	if got := len(recorded()); got != 3 {
		t.Fatalf("got %d requests, want 3", got)
	}
}

func TestSetHostValidatesResponseAndSlot(t *testing.T) {
	t.Run("request shape and success", func(t *testing.T) {
		srv, recorded := newRecordingServer(t, func(w http.ResponseWriter, r *http.Request) {
			if r.Method != http.MethodPost || r.URL.Path != "/hosts" {
				http.Error(w, "bad request", http.StatusBadRequest)
				return
			}
			slot := r.URL.Query().Get("hostslot")
			slotNum := 0
			fmt.Sscanf(slot, "%d", &slotNum)
			writeHosts(w, slotNum, r.URL.Query().Get("hostname"))
		})
		c := New(srv.URL)
		for _, tc := range []struct {
			slot int
			host string
		}{
			{0, "host0"},
			{7, "host7"},
		} {
			hosts, err := c.SetHost(context.Background(), tc.slot, tc.host)
			if err != nil {
				t.Fatalf("slot %d SetHost: %v", tc.slot, err)
			}
			if hosts[tc.slot] != tc.host {
				t.Fatalf("slot %d host = %q, want %q", tc.slot, hosts[tc.slot], tc.host)
			}
		}
		got := recorded()
		if len(got) != 2 {
			t.Fatalf("got %d requests, want 2", len(got))
		}
		for i, wantSlot := range []string{"0", "7"} {
			if got[i].method != http.MethodPost || got[i].path != "/hosts" {
				t.Fatalf("request %d = %s %s", i, got[i].method, got[i].path)
			}
			if got[i].query.Get("hostslot") != wantSlot ||
				got[i].query.Get("hostname") != "host"+wantSlot {
				t.Fatalf("request %d query = %v", i, got[i].query)
			}
		}
	})

	t.Run("local slot bounds send nothing", func(t *testing.T) {
		srv, recorded := newRecordingServer(t, func(w http.ResponseWriter, r *http.Request) {
			t.Errorf("unexpected HTTP request for invalid slot: %s %s", r.Method, r.URL)
		})
		c := New(srv.URL)
		for _, slot := range []int{-1, 8, 99} {
			if _, err := c.SetHost(context.Background(), slot, "host"); err == nil {
				t.Fatalf("SetHost slot %d succeeded, want error", slot)
			}
		}
		if n := len(recorded()); n != 0 {
			t.Fatalf("invalid slots sent %d HTTP requests", n)
		}
	})

	t.Run("short or mismatched host list fails closed", func(t *testing.T) {
		cases := []struct {
			name     string
			body     string
			slot     int
			hostname string
		}{
			{"short list", "a\nb\nc\n", 5, "host"},
			{"mismatched slot", "a\nb\nc\nd\ne\nf\ng\nother\n", 7, "host"},
			{"empty body", "", 0, "host"},
		}
		for _, tc := range cases {
			t.Run(tc.name, func(t *testing.T) {
				srv, _ := newRecordingServer(t, func(w http.ResponseWriter, r *http.Request) {
					fmt.Fprint(w, tc.body)
				})
				c := New(srv.URL)
				if _, err := c.SetHost(context.Background(), tc.slot, tc.hostname); err == nil {
					t.Fatalf("SetHost accepted %q body", tc.body)
				}
			})
		}
	})
}

func TestMountEjectWireModesAndEscaping(t *testing.T) {
	srv, recorded := newRecordingServer(t, func(w http.ResponseWriter, r *http.Request) {
		fmt.Fprint(w, `<html><head></head></html>`)
	})
	c := New(srv.URL + "/")
	ctx := context.Background()
	if err := c.Mount(ctx, 2, 7, "/images/dev/abc/DEV.po", false); err != nil {
		t.Fatalf("read Mount: %v", err)
	}
	if err := c.Mount(ctx, 3, 8, "/images/a b.po", true); err != nil {
		t.Fatalf("write Mount: %v", err)
	}
	if err := c.Eject(ctx, 8); err != nil {
		t.Fatalf("Eject: %v", err)
	}
	got := recorded()
	if len(got) != 3 {
		t.Fatalf("got %d requests, want 3", len(got))
	}
	want := []struct {
		method string
		path   string
		query  map[string]string
	}{
		{http.MethodGet, "/mount", map[string]string{
			"hostslot": "2", "deviceslot": "7", "mode": "1",
			"filename": "/images/dev/abc/DEV.po",
		}},
		{http.MethodGet, "/mount", map[string]string{
			"hostslot": "3", "deviceslot": "8", "mode": "2",
			"filename": "/images/a b.po",
		}},
		{http.MethodGet, "/unmount", map[string]string{"deviceslot": "8"}},
	}
	for i, w := range want {
		if got[i].method != w.method || got[i].path != w.path {
			t.Fatalf("request %d = %s %s, want %s %s", i, got[i].method, got[i].path, w.method, w.path)
		}
		for key, value := range w.query {
			if got[i].query.Get(key) != value {
				t.Fatalf("request %d query[%s] = %q, want %q (query=%v)",
					i, key, got[i].query.Get(key), value, got[i].query)
			}
		}
	}
}

func TestFirmwareErrorPageStatusAndTransportErrors(t *testing.T) {
	t.Run("multiple li messages joined", func(t *testing.T) {
		srv, _ := newRecordingServer(t, func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprint(w, `<html><body><ul><li> Could not mount host slot 3 </li><li> mode should be either 1 for read, or 2 for write. </li></ul></body></html>`)
		})
		err := New(srv.URL).Mount(context.Background(), 3, 0, "/x.po", false)
		if err == nil || !strings.Contains(err.Error(), "Could not mount host slot 3; mode should be either 1 for read, or 2 for write.") {
			t.Fatalf("Mount error = %v, want joined firmware messages", err)
		}
	})

	t.Run("set host error page", func(t *testing.T) {
		srv, _ := newRecordingServer(t, func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprint(w, `<ul><li>invalid host slot</li></ul>`)
		})
		_, err := New(srv.URL).SetHost(context.Background(), 1, "host")
		if err == nil || !strings.Contains(err.Error(), "invalid host slot") {
			t.Fatalf("SetHost error = %v", err)
		}
	})

	t.Run("non-200 status", func(t *testing.T) {
		srv, _ := newRecordingServer(t, func(w http.ResponseWriter, r *http.Request) {
			http.Error(w, "backend down", http.StatusServiceUnavailable)
		})
		err := New(srv.URL).Eject(context.Background(), 1)
		if err == nil || !strings.Contains(err.Error(), "503 Service Unavailable") ||
			!strings.Contains(err.Error(), "fujinet GET /unmount") {
			t.Fatalf("Eject error = %v, want 503 status error", err)
		}
	})

	t.Run("canceled context", func(t *testing.T) {
		srv, _ := newRecordingServer(t, func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprint(w, "ok")
		})
		ctx, cancel := context.WithCancel(context.Background())
		cancel()
		if err := New(srv.URL).Eject(ctx, 0); err == nil {
			t.Fatal("Eject succeeded with canceled context")
		}
	})

	t.Run("invalid base URL", func(t *testing.T) {
		if err := New("://bad").Eject(context.Background(), 0); err == nil {
			t.Fatal("Eject succeeded with invalid base URL")
		}
	})

	t.Run("closed server transport error", func(t *testing.T) {
		srv, _ := newRecordingServer(t, func(w http.ResponseWriter, r *http.Request) {})
		url := srv.URL
		srv.Close()
		if err := New(url).Mount(context.Background(), 0, 0, "/x.po", false); err == nil {
			t.Fatal("Mount succeeded against closed server")
		}
	})
}
