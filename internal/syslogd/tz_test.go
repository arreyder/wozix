package syslogd

import (
	"encoding/json"
	"strings"
	"testing"
	"time"
)

// The same instants the C host test pins (sdk/maux/common/test/tz_host_test.c).
var (
	usStart = time.Unix(1710057600, 0) // 2024-03-10 08:00 UTC
	usEnd   = time.Unix(1730617200, 0) // 2024-11-03 07:00 UTC
	euStart = time.Unix(1711846800, 0) // 2024-03-31 01:00 UTC
	euEnd   = time.Unix(1729990800, 0) // 2024-10-27 01:00 UTC
)

func offsetAt(t *testing.T, z *Zone, at time.Time) (string, int) {
	t.Helper()
	return z.Offset(at)
}

func TestParseTZ(t *testing.T) {
	cases := []struct {
		spec string
		abbr string
		off  int
		at   time.Time
	}{
		{"UTC", "UTC", 0, usStart},
		{"GMT", "GMT", 0, usStart},
		{"EST5EDT", "EST", -5 * 3600, usStart.Add(-time.Hour * 24 * 60)}, // winter
		{"EST5EDT", "EDT", -4 * 3600, usStart.Add(time.Hour * 24)},       // summer
		{"CST6CDT", "CDT", -5 * 3600, usStart},
		{"CST6CDT", "CST", -6 * 3600, usStart.Add(-time.Second)},
		{"CET-1CEST,M3.5.0,M10.5.0/3", "CET", 3600, euStart.Add(-time.Second)},
		{"CET-1CEST,M3.5.0,M10.5.0/3", "CEST", 7200, euStart},
		{"CET-1CEST,M3.5.0,M10.5.0/3", "CET", 3600, euEnd},
		{"AEST-10AEDT,M10.1.0,M4.1.0/3", "AEDT", 11 * 3600, time.Unix(1704067200, 0)}, // Jan
		{"AEST-10AEDT,M10.1.0,M4.1.0/3", "AEST", 10 * 3600, time.Unix(1717200000, 0)}, // Jun
		{"UTC-6", "UTC", 6 * 3600, usStart},                                           // POSIX west-positive
		{"UTC+2", "UTC", -2 * 3600, usStart},
		{"+02:00", "UTC", 2 * 3600, usStart}, // bare extension: east
		{"-05:00", "UTC", -5 * 3600, usStart},
		{"EST5EDT,J60,J300", "EDT", -4 * 3600, usStart},
		{"EST5EDT,59,300", "EDT", -4 * 3600, usStart},
	}
	for _, c := range cases {
		z, err := ParseTZ(c.spec)
		if err != nil {
			t.Fatalf("ParseTZ(%q): %v", c.spec, err)
		}
		abbr, off := offsetAt(t, z, c.at)
		if abbr != c.abbr || off != c.off {
			t.Errorf("%s at %s = %s/%d, want %s/%d", c.spec, c.at,
				abbr, off, c.abbr, c.off)
		}
	}
}

func TestParseTZInvalid(t *testing.T) {
	for _, spec := range []string{
		"ES", "EST", "EST25", "EST5:60", "EST5EDT,M13.1.0,M11.1.0",
		"EST5EDT,M3.0.0,M11.1.0", "EST5EDT,M3.6.0,M11.1.0", "EST5EDT,M3.2.7,M11.1.0",
		"EST5EDT,M3.2.0", "EST5EDT,J0,J300", "EST5EDT,366,10", "EST5EDT,M3.2.0/x,M11.1.0",
		"EST5 EDT", "EST5EDT,", "EST5EDT,,",
	} {
		if _, err := ParseTZ(spec); err == nil {
			t.Errorf("ParseTZ(%q) should fail", spec)
		}
	}
}

func TestSetTZHuman(t *testing.T) {
	defer SetTZ("")
	m, err := Parse([]byte("<13>apple2 logger: hi"),
		time.Date(2026, 12, 8, 3, 4, 5, 0, time.UTC))
	if err != nil {
		t.Fatal(err)
	}
	if err := SetTZ("CST6CDT"); err != nil {
		t.Fatal(err)
	}
	// 03:04:05 UTC is 21:04:05 CST the previous day.
	if got, want := m.Human(), "2026-12-07T21:04:05-06:00 apple2 logger: hi"; got != want {
		t.Fatalf("human = %q, want %q", got, want)
	}
	// The JSON contract stays UTC.
	b, err := json.Marshal(m)
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(string(b), `"ts":"2026-12-08T03:04:05Z"`) {
		t.Fatalf("JSON ts must stay UTC: %s", b)
	}
	if err := SetTZ("bogus"); err == nil {
		t.Fatal("SetTZ(bogus) should fail")
	}
	if err := SetTZ(""); err != nil {
		t.Fatal(err)
	}
	if got, want := m.Human(), "2026-12-08T03:04:05Z apple2 logger: hi"; got != want {
		t.Fatalf("reset human = %q, want %q", got, want)
	}
}
