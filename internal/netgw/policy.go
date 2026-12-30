package netgw

import (
	"context"
	"errors"
	"fmt"
	"net"
	"net/netip"
	"strconv"
	"strings"
	"time"
)

// Rule allows destinations by host name or by address range, on the listed
// ports (none = any port).
type Rule struct {
	Host  string `json:"host,omitempty"` // "example.org" or "*.example.org"
	CIDR  string `json:"cidr,omitempty"` // "203.0.113.0/24", "127.0.0.1/32"
	Ports []int  `json:"ports,omitempty"`
}

// Policy decides which destinations the gateway will connect to. The empty
// policy allows nothing: the gateway is an explicit allow-list, never an
// open proxy.
//
// A host rule admits a name only while it resolves to PUBLIC addresses;
// loopback, private, link-local, CGNAT, multicast and unspecified addresses
// need an explicit CIDR rule. The check runs on the resolved address that
// is then dialled, so DNS cannot rebind an allowed name onto the host's
// private networks between the check and the connection.
type Policy struct {
	Allow []Rule `json:"allow"`
}

// ErrDenied is wrapped by every policy refusal.
var ErrDenied = errors.New("destination not allowed by gateway policy")

func portOK(r Rule, port int) bool {
	if len(r.Ports) == 0 {
		return true
	}
	for _, p := range r.Ports {
		if p == port {
			return true
		}
	}
	return false
}

func hostMatch(pattern, host string) bool {
	pattern, host = strings.ToLower(strings.TrimSuffix(pattern, ".")), strings.ToLower(strings.TrimSuffix(host, "."))
	if suf, ok := strings.CutPrefix(pattern, "*."); ok {
		return strings.HasSuffix(host, "."+suf)
	}
	return pattern == host
}

// Public reports whether a is a globally routable unicast address.
func Public(a netip.Addr) bool {
	a = a.Unmap()
	if !a.IsValid() || a.IsLoopback() || a.IsPrivate() || a.IsLinkLocalUnicast() || a.IsLinkLocalMulticast() ||
		a.IsMulticast() || a.IsUnspecified() || a.IsInterfaceLocalMulticast() {
		return false
	}
	for _, p := range []string{"0.0.0.0/8", "100.64.0.0/10", "192.0.0.0/24", "198.18.0.0/15", "240.0.0.0/4"} {
		if netip.MustParsePrefix(p).Contains(a) {
			return false
		}
	}
	return true
}

// AllowAddr reports whether host (as named by the client) may be reached at
// the resolved address a on port.
func (p *Policy) AllowAddr(host string, a netip.Addr, port int) bool {
	if port < 1 || port > 65535 {
		return false
	}
	a = a.Unmap()
	for _, r := range p.Allow {
		if r.CIDR != "" && portOK(r, port) {
			if pr, err := netip.ParsePrefix(r.CIDR); err == nil && pr.Contains(a) {
				return true
			}
		}
	}
	if !Public(a) {
		return false
	}
	for _, r := range p.Allow {
		if r.Host != "" && portOK(r, port) && hostMatch(r.Host, host) {
			return true
		}
	}
	return false
}

// MayAllow is the cheap check before resolution: false when no rule could
// ever admit host:port, so OPEN can fail at once.
func (p *Policy) MayAllow(host string, port int) bool {
	if host == "" || port < 1 || port > 65535 {
		return false
	}
	if a, err := netip.ParseAddr(host); err == nil {
		return p.AllowAddr(host, a, port)
	}
	for _, r := range p.Allow {
		if !portOK(r, port) {
			continue
		}
		if r.CIDR != "" || hostMatch(r.Host, host) {
			return true
		}
	}
	return false
}

// Validate reports malformed rules.
func (p *Policy) Validate() error {
	for i, r := range p.Allow {
		if (r.Host == "") == (r.CIDR == "") {
			return fmt.Errorf("rule %d: exactly one of host or cidr", i)
		}
		if r.CIDR != "" {
			if _, err := netip.ParsePrefix(r.CIDR); err != nil {
				return fmt.Errorf("rule %d: %v", i, err)
			}
		}
		for _, port := range r.Ports {
			if port < 1 || port > 65535 {
				return fmt.Errorf("rule %d: invalid port %d", i, port)
			}
		}
	}
	return nil
}

// Dialer returns a DialContext that resolves, checks every candidate
// address against p, and dials only an allowed address.
func (p *Policy) Dialer(timeout time.Duration, resolver *net.Resolver) func(ctx context.Context, network, addr string) (net.Conn, error) {
	if resolver == nil {
		resolver = net.DefaultResolver
	}
	d := &net.Dialer{Timeout: timeout}
	return func(ctx context.Context, network, addr string) (net.Conn, error) {
		ctx, cancel := context.WithTimeout(ctx, timeout)
		defer cancel()
		host, ps, err := net.SplitHostPort(addr)
		if err != nil {
			return nil, err
		}
		port, err := strconv.Atoi(ps)
		if err != nil || port < 1 || port > 65535 {
			return nil, fmt.Errorf("invalid port in %q", addr)
		}
		var addrs []netip.Addr
		if a, err := netip.ParseAddr(host); err == nil {
			addrs = []netip.Addr{a}
		} else {
			ips, err := resolver.LookupNetIP(ctx, "ip", host)
			if err != nil {
				return nil, err
			}
			addrs = ips
		}
		var dialErr error
		for _, a := range addrs {
			if p.AllowAddr(host, a, port) {
				var conn net.Conn
				conn, dialErr = d.DialContext(ctx, network, netip.AddrPortFrom(a.Unmap(), uint16(port)).String())
				if dialErr == nil {
					return conn, nil
				}
			}
		}
		if dialErr != nil {
			return nil, dialErr
		}
		return nil, fmt.Errorf("%s: %w", addr, ErrDenied)
	}
}
