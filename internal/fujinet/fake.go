package fujinet

import (
	"fmt"
	"net/http"
	"strconv"
	"strings"
	"sync"
)

// Fake mirrors the firmware's validation for the three endpoints we use
// (6912b45 httpServiceBrowse.cpp mount_file / eject_slot, post_handler_hosts),
// including its "200 + error page with <li>" error convention.
type Fake struct {
	mu     sync.Mutex
	Hosts  [8]string
	Slots  map[int]FakeMount
	Calls  []string
	MaxDev int // MAX_DISK_DEVICES = MAX_MOUNT_SLOTS: 10 for BUILD_APPLE (lib/config/fnConfig.h @ 6912b45)
}

// FakeMount records a mounted image.
type FakeMount struct {
	HostSlot int
	Path     string
	Write    bool
}

func NewFake() *Fake { return &Fake{Slots: map[int]FakeMount{}, MaxDev: 10} }

func (f *Fake) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	f.mu.Lock()
	defer f.mu.Unlock()
	q := r.URL.Query()
	f.Calls = append(f.Calls, r.Method+" "+r.URL.Path)
	qi := func(k string) int {
		v, err := strconv.Atoi(q.Get(k))
		if err != nil {
			return -1
		}
		return v
	}
	errPage := func(msgs ...string) {
		fmt.Fprintf(w, "<html><body><h1>Error</h1><ul><li>%s</li></ul></body></html>", strings.Join(msgs, "</li><li>"))
	}
	switch {
	case r.URL.Path == "/hosts" && r.Method == http.MethodPost:
		hs := qi("hostslot")
		if hs >= 0 && hs < 8 {
			f.Hosts[hs] = q.Get("hostname")
		}
		for _, h := range f.Hosts {
			fmt.Fprintln(w, h)
		}
	case r.URL.Path == "/mount":
		hs, ds, mode := qi("hostslot"), qi("deviceslot"), qi("mode")
		var errs []string
		if hs < 0 || hs >= 8 {
			errs = append(errs, "hostslot must be between 0 and 7")
		}
		if ds < 0 || ds >= f.MaxDev {
			errs = append(errs, fmt.Sprintf("deviceslot must be between 0 and %d", f.MaxDev-1))
		}
		if mode != 1 && mode != 2 {
			errs = append(errs, "mode should be either 1 for read, or 2 for write.")
		}
		if q.Get("filename") == "" {
			errs = append(errs, "filename is empty")
		}
		if len(errs) == 0 && f.Hosts[hs] == "" {
			errs = append(errs, fmt.Sprintf("Could not mount host slot %d", hs))
		}
		if len(errs) > 0 {
			errPage(errs...)
			return
		}
		f.Slots[ds] = FakeMount{HostSlot: hs, Path: q.Get("filename"), Write: mode == 2}
		fmt.Fprint(w, "<html><head><meta http-equiv=\"refresh\" content=\"0; url=/\"></head></html>")
	case r.URL.Path == "/unmount":
		delete(f.Slots, qi("deviceslot"))
		fmt.Fprint(w, "<html><head><meta http-equiv=\"refresh\" content=\"0; url=/\"></head></html>")
	default:
		http.NotFound(w, r)
	}
}
