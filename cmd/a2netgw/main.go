// a2netgw: the serial network gateway for Apple II programs (internal/netgw,
// protocol v3). It listens for the emulator's SSC socket (or a serial
// adapter bridged to TCP) and carries out network requests under an
// explicit destination policy.
//
//	a2netgw -listen 127.0.0.1:PORT -allow '*.example.org:443' -allow 192.0.2.0/24:22
//	a2netgw -listen 127.0.0.1:PORT -config policy.json [-ca extra-roots.pem]
//
// With no -allow and no -config every destination is refused: the gateway
// is never an open proxy. TLS certificates are verified against the system
// roots (plus -ca). Listen on loopback: the serial line itself carries no
// authentication, so whoever reaches this port speaks for the Apple.
package main

import (
	"crypto/x509"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"log"
	"net"
	"net/netip"
	"os"
	"strconv"
	"strings"
	"time"

	"go.bug.st/serial"

	"apple2-lab/internal/netgw"
)

type stdioLink struct {
	io.Reader
	io.Writer
}

func (stdioLink) Close() error { return nil }

type allowFlag []netgw.Rule

func (a *allowFlag) String() string { return "" }

// Set parses HOST[:PORT] or CIDR[:PORT] (PORT may repeat as :80,443).
func (a *allowFlag) Set(v string) error {
	r := netgw.Rule{}
	// A bare CIDR wins first, so an IPv6 prefix such as ::/0 or fe80::/10 is
	// not mistaken for "host:ports" (its own ':' is not a port separator).
	if _, err := netip.ParsePrefix(v); err == nil {
		r.CIDR = v
		*a = append(*a, r)
		return nil
	}
	spec, ports, _ := strings.Cut(v, ":")
	if strings.Contains(spec, "/") {
		r.CIDR = spec
	} else {
		r.Host = spec
	}
	if ports != "" {
		for _, p := range strings.Split(ports, ",") {
			n, err := strconv.Atoi(p)
			if err != nil {
				return err
			}
			r.Ports = append(r.Ports, n)
		}
	}
	*a = append(*a, r)
	return nil
}

// serverOptions is everything main() learns from the command line, parsed
// out so unit tests can check defaults and overrides without launching a
// listener (flag parsing has no side effects).
type serverOptions struct {
	addr      string
	stdio     bool
	device    string
	cfgPath   string
	caPath    string
	idle      time.Duration
	verbose   bool
	allowPing bool
	maxCredit int
	allow     allowFlag
}

func parseOptions(args []string) (serverOptions, error) {
	var o serverOptions
	fs := flag.NewFlagSet("a2netgw", flag.ContinueOnError)
	fs.StringVar(&o.addr, "listen", "127.0.0.1:6502", "TCP address to listen on")
	fs.BoolVar(&o.stdio, "stdio", false, "serve a serial bridge over stdin and stdout")
	fs.StringVar(&o.device, "serial", "", "exclusively open a local serial device at 9600 8N1")
	fs.StringVar(&o.cfgPath, "config", "", "JSON policy file: {\"allow\":[{\"host\":...,\"cidr\":...,\"ports\":[...]}]}")
	fs.StringVar(&o.caPath, "ca", "", "PEM file of extra trusted root certificates")
	fs.DurationVar(&o.idle, "idle", 120*time.Second, "close connections idle this long")
	fs.BoolVar(&o.verbose, "v", false, "log requests")
	fs.BoolVar(&o.allowPing, "allow-ping", false, "answer gateway ping probes (CmdPing); default refuses them")
	fs.IntVar(&o.maxCredit, "max-credit", 1, "maximum outstanding reply credits (1..8)")
	fs.Var(&o.allow, "allow", "allowed destination HOST[:PORTS] or CIDR[:PORTS] (repeatable)")
	if err := fs.Parse(args); err != nil {
		return o, err
	}
	if o.maxCredit < 1 || o.maxCredit > 8 {
		return o, fmt.Errorf("max-credit must be 1..8")
	}
	if o.stdio && o.device != "" {
		return o, errBothTransports
	}
	return o, nil
}

var errBothTransports = errors.New("choose one of -stdio or -serial")

func main() {
	o, err := parseOptions(os.Args[1:])
	if err != nil {
		log.Fatal(err)
	}
	addr, stdio, device := o.addr, o.stdio, o.device
	cfgPath, caPath := o.cfgPath, o.caPath
	idle, verbose := o.idle, o.verbose
	allow := o.allow

	cfg := netgw.Config{IdleTimeout: idle, AllowPing: o.allowPing, MaxCredit: o.maxCredit}
	if cfgPath != "" {
		b, err := os.ReadFile(cfgPath)
		if err != nil {
			log.Fatal(err)
		}
		if err := json.Unmarshal(b, &cfg.Policy); err != nil {
			log.Fatalf("%s: %v", cfgPath, err)
		}
	}
	cfg.Policy.Allow = append(cfg.Policy.Allow, allow...)
	if err := cfg.Policy.Validate(); err != nil {
		log.Fatal(err)
	}
	if len(cfg.Policy.Allow) == 0 {
		log.Print("warning: empty policy, every destination will be refused (use -allow or -config)")
	}
	if caPath != "" {
		pool, err := x509.SystemCertPool()
		if err != nil {
			pool = x509.NewCertPool()
		}
		pem, err := os.ReadFile(caPath)
		if err != nil || !pool.AppendCertsFromPEM(pem) {
			log.Fatalf("%s: no certificates", caPath)
		}
		cfg.RootCAs = pool
	}
	if verbose {
		cfg.Log = log.Printf
	}
	if stdio || device != "" {
		var link io.ReadWriteCloser = stdioLink{os.Stdin, os.Stdout}
		if device != "" {
			port, err := serial.Open(device, &serial.Mode{BaudRate: 9600, DataBits: 8})
			if err != nil {
				log.Fatal(err)
			}
			link = port
		}
		g := netgw.New(cfg)
		err := g.Serve(link)
		g.Close()
		if err != nil && err != io.EOF {
			log.Fatal(err)
		}
		return
	}
	l, err := net.Listen("tcp", addr)
	if err != nil {
		log.Fatal(err)
	}
	log.Printf("a2netgw (protocol v%d) listening on %s, %d policy rules", netgw.Version, l.Addr(), len(cfg.Policy.Allow))
	for {
		c, err := l.Accept()
		if err != nil {
			log.Fatal(err)
		}
		g := netgw.New(cfg)
		log.Printf("%s ended: %v", c.RemoteAddr(), g.Serve(c))
		g.Close()
	}
}
