// a2netgw: the serial network gateway for Apple II programs (internal/netgw,
// protocol v2). It listens for the emulator's SSC socket (or a serial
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
	"flag"
	"log"
	"net"
	"os"
	"strconv"
	"strings"
	"time"

	"apple2-lab/internal/netgw"
)

type allowFlag []netgw.Rule

func (a *allowFlag) String() string { return "" }

// Set parses HOST[:PORT] or CIDR[:PORT] (PORT may repeat as :80,443).
func (a *allowFlag) Set(v string) error {
	r := netgw.Rule{}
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

func main() {
	addr := flag.String("listen", "127.0.0.1:6502", "TCP address to listen on")
	cfgPath := flag.String("config", "", "JSON policy file: {\"allow\":[{\"host\":...,\"cidr\":...,\"ports\":[...]}]}")
	caPath := flag.String("ca", "", "PEM file of extra trusted root certificates")
	idle := flag.Duration("idle", 120*time.Second, "close connections idle this long")
	verbose := flag.Bool("v", false, "log requests")
	var allow allowFlag
	flag.Var(&allow, "allow", "allowed destination HOST[:PORTS] or CIDR[:PORTS] (repeatable)")
	flag.Parse()

	cfg := netgw.Config{IdleTimeout: *idle}
	if *cfgPath != "" {
		b, err := os.ReadFile(*cfgPath)
		if err != nil {
			log.Fatal(err)
		}
		if err := json.Unmarshal(b, &cfg.Policy); err != nil {
			log.Fatalf("%s: %v", *cfgPath, err)
		}
	}
	cfg.Policy.Allow = append(cfg.Policy.Allow, allow...)
	if err := cfg.Policy.Validate(); err != nil {
		log.Fatal(err)
	}
	if len(cfg.Policy.Allow) == 0 {
		log.Print("warning: empty policy, every destination will be refused (use -allow or -config)")
	}
	if *caPath != "" {
		pool, err := x509.SystemCertPool()
		if err != nil {
			pool = x509.NewCertPool()
		}
		pem, err := os.ReadFile(*caPath)
		if err != nil || !pool.AppendCertsFromPEM(pem) {
			log.Fatalf("%s: no certificates", *caPath)
		}
		cfg.RootCAs = pool
	}
	if *verbose {
		cfg.Log = log.Printf
	}
	l, err := net.Listen("tcp", *addr)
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
