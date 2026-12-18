// Package syslogd is a small RFC 3164 UDP syslog collector for Apple II
// lab use: an Apple IIe (which may lack an RTC, so the timestamp is
// optional) sends "<pri>..." datagrams; the server stamps receipt time in
// UTC, sanitizes control characters, and appends one JSON object per line
// plus an optional human-readable line to the output file.
package syslogd

import (
	"encoding/json"
	"fmt"
	"strings"
	"time"
)

// MaxDatagram is the largest accepted UDP payload. Larger packets are
// dropped whole (counted, never truncated: a truncated syslog line would
// be worse than a missing one).
const MaxDatagram = 1024

// Message is one parsed syslog datagram with host receipt time.
type Message struct {
	Time     time.Time `json:"ts"`
	Facility int       `json:"facility"`
	Severity int       `json:"severity"`
	Hostname string    `json:"host"`
	Tag      string    `json:"tag"`
	Msg      string    `json:"msg"`
}

// zone is the human-line timestamp zone; nil means UTC.  The JSONL "ts"
// field is always UTC -- only the human rendering follows TZ.
var zone *Zone

// SetTZ configures the human-readable timestamp zone (a POSIX TZ string
// like "CST6CDT", or empty for UTC).  It returns an error for a malformed
// string; the JSONL output is unaffected either way.
func SetTZ(spec string) error {
	if strings.TrimSpace(spec) == "" {
		zone = nil
		return nil
	}
	z, err := ParseTZ(spec)
	if err != nil {
		return err
	}
	zone = z
	return nil
}

// stamp renders the receipt time for the human line: UTC ("...Z") by
// default, or the configured local zone with its offset.
func (m Message) stamp() string {
	if zone == nil {
		return m.Time.UTC().Format(time.RFC3339)
	}
	abbr, off := zone.Offset(m.Time)
	return m.Time.In(time.FixedZone(abbr, off)).Format(time.RFC3339)
}

// Human renders the message as "RFC3339 host tag: msg".
func (m Message) Human() string {
	if m.Tag == "" {
		return fmt.Sprintf("%s %s: %s", m.stamp(), m.Hostname, m.Msg)
	}
	return fmt.Sprintf("%s %s %s: %s", m.stamp(), m.Hostname, m.Tag, m.Msg)
}

// Sanitize replaces C0 controls (other than tab) and DEL with U+FFFD so
// logged output can never smuggle terminal escapes or break JSONL framing.
func Sanitize(s string) string {
	return strings.Map(func(r rune) rune {
		if r == '\t' {
			return r
		}
		if r < 0x20 || r == 0x7F {
			return 0xFFFD
		}
		return r
	}, s)
}

var months = map[string]bool{
	"Jan": true, "Feb": true, "Mar": true, "Apr": true, "May": true, "Jun": true,
	"Jul": true, "Aug": true, "Sep": true, "Oct": true, "Nov": true, "Dec": true,
}

// stripTimestamp removes a leading RFC 3164 timestamp ("Mmm dd hh:mm:ss",
// day space-padded to 15 bytes) if present, returning the rest. The year is
// absent by design; the caller stamps receipt time instead. Token splitting
// cannot do this job: a space-padded single-digit day ("Oct  1") produces an
// empty token that naive field counting misreads.
func stripTimestamp(s string) (string, bool) {
	if len(s) < 15 {
		return s, false
	}
	if !months[s[0:3]] {
		return s, false
	}
	if s[3] != ' ' {
		return s, false
	}
	if s[4] != ' ' && (s[4] < '0' || s[4] > '9') {
		return s, false
	}
	if s[5] < '0' || s[5] > '9' {
		return s, false
	}
	if s[6] != ' ' {
		return s, false
	}
	t := s[7:15]
	if t[2] != ':' || t[5] != ':' {
		return s, false
	}
	for _, c := range t[0:2] + t[3:5] + t[6:8] {
		if c < '0' || c > '9' {
			return s, false
		}
	}
	return strings.TrimLeft(s[15:], " "), true
}

// Parse decodes one RFC 3164 datagram. The timestamp is optional (an
// Apple IIe without an RTC omits it); hostname defaults to "-" when the
// packet starts straight with "tag: ...". Facility/severity come from
// the <> priority; pri must be 0-191 per RFC 3164 §4.1.
func Parse(pkt []byte, now time.Time) (Message, error) {
	var m Message
	s := string(pkt)
	if len(s) < 3 || s[0] != '<' {
		return m, fmt.Errorf("syslogd: missing priority")
	}
	end := strings.IndexByte(s, '>')
	if end < 2 || end > 4 {
		return m, fmt.Errorf("syslogd: bad priority")
	}
	pri := 0
	for _, c := range s[1:end] {
		if c < '0' || c > '9' {
			return m, fmt.Errorf("syslogd: non-numeric priority")
		}
		pri = pri*10 + int(c-'0')
	}
	if pri > 191 {
		return m, fmt.Errorf("syslogd: priority %d out of range 0-191", pri)
	}
	m.Facility, m.Severity = pri>>3, pri&7
	m.Time = now.UTC()
	rest := strings.TrimLeft(s[end+1:], " ")
	if r, ok := stripTimestamp(rest); ok {
		rest = r
	}
	// Hostnames cannot contain ':' (IPv6 literals excepted; out of scope
	// for an Apple IIe sender), so a first token holding ':' means the
	// packet starts straight with "tag: ...".
	hostFields := strings.SplitN(rest, " ", 2)
	if len(hostFields) == 2 && !strings.Contains(hostFields[0], ":") {
		m.Hostname = hostFields[0]
		rest = hostFields[1]
	} else {
		m.Hostname = "-"
	}
	// Tag is "tag:" or "tag[pid]:"; anything else is bare message text.
	if i := strings.IndexByte(rest, ':'); i > 0 && !strings.Contains(rest[:i], " ") {
		m.Tag = strings.TrimSuffix(rest[:i], "]")
		if j := strings.IndexByte(m.Tag, '['); j >= 0 {
			m.Tag = m.Tag[:j]
		}
		rest = strings.TrimLeft(rest[i+1:], " ")
	}
	m.Msg = Sanitize(rest)
	m.Hostname = Sanitize(m.Hostname)
	m.Tag = Sanitize(m.Tag)
	if m.Hostname == "" {
		m.Hostname = "-"
	}
	return m, nil
}

// MarshalJSONL renders one JSON object per line for the output file.
func MarshalJSONL(m Message) []byte {
	b, err := json.Marshal(m)
	if err != nil {
		return nil
	}
	return append(b, '\n')
}
