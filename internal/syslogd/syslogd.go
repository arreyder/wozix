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

// Human renders the message as "RFC3339 host tag: msg".
func (m Message) Human() string {
	if m.Tag == "" {
		return fmt.Sprintf("%s %s: %s", m.Time.UTC().Format(time.RFC3339), m.Hostname, m.Msg)
	}
	return fmt.Sprintf("%s %s %s: %s", m.Time.UTC().Format(time.RFC3339), m.Hostname, m.Tag, m.Msg)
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

// isTimestamp reports whether f starts with an RFC 3164 timestamp
// ("Mmm dd hh:mm:ss", day space-padded). The year is absent by design;
// callers stamp receipt time instead.
func isTimestamp(f []string) bool {
	if len(f) < 3 {
		return false
	}
	m, d, t := f[0], f[1], f[2]
	if len(m) != 3 || !months[m] {
		return false
	}
	if len(d) != 2 || (d[0] != ' ' && (d[0] < '0' || d[0] > '9')) || d[1] < '0' || d[1] > '9' {
		return false
	}
	if len(t) != 8 || t[2] != ':' || t[5] != ':' {
		return false
	}
	for _, c := range t[0:2] + t[3:5] + t[6:8] {
		if c < '0' || c > '9' {
			return false
		}
	}
	return true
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
	fields := strings.SplitN(rest, " ", 4)
	if len(fields) >= 3 && isTimestamp(fields[:3]) {
		rest = ""
		if len(fields) == 4 {
			rest = strings.TrimLeft(fields[3], " ")
		}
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
