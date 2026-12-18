// Package syslogd: POSIX TZ parsing for the human-readable timestamp.
//
// The collector's JSONL "ts" stays UTC (a stable machine contract); the
// human line can render the receipt time in the lab's local zone.  This
// mirrors the maux C helper (sdk/maux/common/tz.c, A2-1637) so a guest
// `logger` and the host collector agree on what CST6CDT means: POSIX
// std offset [dst [offset] [,start,end]] with M/J/n rules and the bare
// +02:00 / -05:00 extension.
package syslogd

import (
	"fmt"
	"strconv"
	"strings"
	"time"
)

type tzRule struct {
	kind           byte // 'M', 'J' or 'n'
	mon, week, dow int
	day            int
	at             int // seconds after local midnight
}

// Zone is a parsed POSIX TZ zone.
type Zone struct {
	std, dst       string
	stdOff, dstOff int // seconds east of UTC
	hasDST         bool
	start, end     tzRule
}

func isLeap(y int) bool { return y%4 == 0 && (y%100 != 0 || y%400 == 0) }

func daysInMonth(y, m int) int {
	dim := []int{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31}
	if m == 2 && isLeap(y) {
		return 29
	}
	return dim[m-1]
}

func daysFrom1970(y, m, d int) int {
	days := 0
	if y >= 1970 {
		for i := 1970; i < y; i++ {
			days += 365
			if isLeap(i) {
				days++
			}
		}
	} else {
		for i := y; i < 1970; i++ {
			days -= 365
			if isLeap(i) {
				days--
			}
		}
	}
	for i := 1; i < m; i++ {
		days += daysInMonth(y, i)
	}
	return days + d - 1
}

func civilFromDays(days int) (y, m, d int) {
	y, m = 1970, 1
	for {
		dim := 365
		if isLeap(y) {
			dim++
		}
		if days < dim {
			break
		}
		days -= dim
		y++
	}
	for days < 0 {
		y--
		dim := 365
		if isLeap(y) {
			dim++
		}
		days += dim
	}
	for m = 1; m < 12; m++ {
		dim := daysInMonth(y, m)
		if days < dim {
			break
		}
		days -= dim
	}
	return y, m, days + 1
}

func parseName(s string) (string, string, error) {
	n := 0
	for n < len(s) && ((s[n] >= 'A' && s[n] <= 'Z') || (s[n] >= 'a' && s[n] <= 'z')) {
		n++
	}
	if n < 3 || n > 7 {
		return "", s, fmt.Errorf("syslogd: bad zone name %q", s)
	}
	return s[:n], s[n:], nil
}

func parseHMS(s string, allowSign bool) (int, string, error) {
	sign := 1
	if len(s) > 0 && (s[0] == '+' || s[0] == '-') {
		if !allowSign {
			return 0, s, fmt.Errorf("syslogd: sign not allowed here")
		}
		if s[0] == '-' {
			sign = -1
		}
		s = s[1:]
	}
	digits := func(max int) (int, error) {
		v := 0
		for len(s) > 0 && s[0] >= '0' && s[0] <= '9' {
			v = v*10 + int(s[0]-'0')
			if v > max {
				return 0, fmt.Errorf("syslogd: value out of range")
			}
			s = s[1:]
		}
		return v, nil
	}
	hh, err := digits(24)
	if err != nil || hh < 0 {
		return 0, s, fmt.Errorf("syslogd: bad hour")
	}
	mm, ss := 0, 0
	if strings.HasPrefix(s, ":") {
		s = s[1:]
		if len(s) < 2 || s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9' {
			return 0, s, fmt.Errorf("syslogd: bad minutes")
		}
		mm = int(s[0]-'0')*10 + int(s[1]-'0')
		s = s[2:]
		if mm > 59 {
			return 0, s, fmt.Errorf("syslogd: minutes out of range")
		}
		if strings.HasPrefix(s, ":") {
			s = s[1:]
			if len(s) < 2 || s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9' {
				return 0, s, fmt.Errorf("syslogd: bad seconds")
			}
			ss = int(s[0]-'0')*10 + int(s[1]-'0')
			s = s[2:]
			if ss > 59 {
				return 0, s, fmt.Errorf("syslogd: seconds out of range")
			}
		}
	}
	return sign * (hh*3600 + mm*60 + ss), s, nil
}

func parseRule(s string) (tzRule, string, error) {
	r := tzRule{at: 2 * 3600}
	if strings.HasPrefix(s, "M") {
		s = s[1:]
		num := func(max int) (int, error) {
			i := 0
			for i < len(s) && s[i] >= '0' && s[i] <= '9' {
				i++
			}
			if i == 0 {
				return 0, fmt.Errorf("syslogd: bad M rule")
			}
			v, err := strconv.Atoi(s[:i])
			if err != nil || v < 0 || v > max {
				return 0, fmt.Errorf("syslogd: M value out of range")
			}
			s = s[i:]
			return v, nil
		}
		var err error
		if r.mon, err = num(12); err != nil || r.mon < 1 {
			return r, s, fmt.Errorf("syslogd: bad M month")
		}
		if !strings.HasPrefix(s, ".") {
			return r, s, fmt.Errorf("syslogd: bad M rule")
		}
		s = s[1:]
		if r.week, err = num(5); err != nil || r.week < 1 {
			return r, s, fmt.Errorf("syslogd: bad M week")
		}
		if !strings.HasPrefix(s, ".") {
			return r, s, fmt.Errorf("syslogd: bad M rule")
		}
		s = s[1:]
		if r.dow, err = num(6); err != nil {
			return r, s, fmt.Errorf("syslogd: bad M day")
		}
		r.kind = 'M'
		if strings.HasPrefix(s, "/") {
			at, rest, err := parseHMS(s[1:], false)
			if err != nil {
				return r, s, fmt.Errorf("syslogd: bad M time")
			}
			r.at = at
			s = rest
		}
		return r, s, nil
	}
	j := false
	if strings.HasPrefix(s, "J") {
		j = true
		s = s[1:]
	}
	i := 0
	for i < len(s) && s[i] >= '0' && s[i] <= '9' {
		i++
	}
	if i == 0 {
		return r, s, fmt.Errorf("syslogd: bad rule")
	}
	n, err := strconv.Atoi(s[:i])
	if err != nil || n > 365 || (j && n < 1) {
		return r, s, fmt.Errorf("syslogd: rule day out of range")
	}
	s = s[i:]
	if j {
		r.kind = 'J'
	} else {
		r.kind = 'n'
	}
	r.day = n
	if strings.HasPrefix(s, "/") {
		at, rest, err := parseHMS(s[1:], false)
		if err != nil || rest != "" {
			return r, s, fmt.Errorf("syslogd: bad rule time")
		}
		r.at = at
		s = rest
	}
	return r, s, nil
}

// ParseTZ parses a POSIX TZ string (or the bare +02:00 / -05:00 extension).
func ParseTZ(spec string) (*Zone, error) {
	z := &Zone{std: "UTC"}
	s := strings.TrimSpace(spec)
	if s == "" {
		return z, nil
	}
	if s[0] == '+' || s[0] == '-' {
		// bare offset: intuitive sign, east of UTC
		off, rest, err := parseHMS(s, true)
		if err != nil || rest != "" {
			return nil, fmt.Errorf("syslogd: bad offset %q", spec)
		}
		z.stdOff = off // the bare extension is already east-of-UTC
		return z, nil
	}
	name, rest, err := parseName(s)
	if err != nil {
		return nil, err
	}
	z.std = name
	s = rest
	if s == "" {
		if name == "UTC" || name == "GMT" || name == "UT" {
			return z, nil
		}
		return nil, fmt.Errorf("syslogd: zone %q needs an offset", name)
	}
	off, rest, err := parseHMS(s, true)
	if err != nil {
		return nil, err
	}
	z.stdOff = -off
	s = rest
	if s == "" {
		return z, nil
	}
	if s[0] < 'A' || (s[0] > 'Z' && s[0] < 'a') || s[0] > 'z' {
		return nil, fmt.Errorf("syslogd: junk after offset")
	}
	dname, rest, err := parseName(s)
	if err != nil {
		return nil, err
	}
	z.dst, z.hasDST = dname, true
	z.dstOff = z.stdOff + 3600
	s = rest
	if s != "" && s[0] != ',' {
		off, rest, err = parseHMS(s, true)
		if err != nil {
			return nil, err
		}
		z.dstOff = -off
		s = rest
	}
	if strings.HasPrefix(s, ",") {
		s = s[1:]
		if z.start, s, err = parseRule(s); err != nil {
			return nil, err
		}
		if !strings.HasPrefix(s, ",") {
			return nil, fmt.Errorf("syslogd: two rules are required")
		}
		if z.end, s, err = parseRule(s[1:]); err != nil {
			return nil, err
		}
	} else {
		z.start = tzRule{kind: 'M', mon: 3, week: 2, dow: 0, at: 2 * 3600}
		z.end = tzRule{kind: 'M', mon: 11, week: 1, dow: 0, at: 2 * 3600}
	}
	if s != "" {
		return nil, fmt.Errorf("syslogd: junk at %q", s)
	}
	return z, nil
}

func ruleDays(r tzRule, year int) (int, bool) {
	if r.kind == 'M' {
		dim := daysInMonth(year, r.mon)
		wd := (daysFrom1970(year, r.mon, 1) + 4) % 7
		if wd < 0 {
			wd += 7
		}
		day := 1 + (r.dow-wd+7)%7 + (r.week-1)*7
		for day > dim {
			day -= 7
		}
		return daysFrom1970(year, r.mon, day), true
	}
	n := r.day
	if r.kind == 'J' {
		if isLeap(year) && n >= 60 {
			n++
		}
		n--
	} else if n > 365 || (n == 365 && !isLeap(year)) {
		return 0, false
	}
	return daysFrom1970(year, 1, 1) + n, true
}

func ruleUTC(z *Zone, r tzRule, year int, end bool) (int64, bool) {
	days, ok := ruleDays(r, year)
	if !ok {
		return 0, false
	}
	off := z.stdOff
	if end {
		off = z.dstOff
	}
	return int64(days)*86400 + int64(r.at) - int64(off), true
}

func floorDiv(a, b int64) int64 {
	q := a / b
	if a%b != 0 && (a < 0) != (b < 0) {
		q--
	}
	return q
}

func (z *Zone) isDST(t int64) bool {
	if z == nil || !z.hasDST {
		return false
	}
	year, _, _ := civilFromDays(int(floorDiv(t+int64(z.stdOff), 86400)))
	start, ok1 := ruleUTC(z, z.start, year, false)
	end, ok2 := ruleUTC(z, z.end, year, true)
	if !ok1 || !ok2 {
		return false
	}
	if start <= end {
		return t >= start && t < end
	}
	return t >= start || t < end
}

// Offset returns the abbreviation and seconds east of UTC at t.
func (z *Zone) Offset(t time.Time) (string, int) {
	if z == nil {
		return "UTC", 0
	}
	if z.hasDST && z.isDST(t.Unix()) {
		return z.dst, z.dstOff
	}
	return z.std, z.stdOff
}
