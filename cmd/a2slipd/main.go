// a2slipd is the host bridge for Native IP-over-Serial (A2-664).
//
//	a2slipd -listen 127.0.0.1:9000            # MAME -sl2 ssc -bitb socket.127.0.0.1:9000
//	a2slipd -dev /dev/ttyUSB0                 # a real serial link
//	a2slipd -listen ... -pcap /tmp/slip.pcap  # raw-IP capture
//
// It speaks the Apple's exact framing (internal/slipbridge) and RFC 1144
// compression (internal/vjhc), and is a zero-root IPv4 peer: it answers ICMP
// Echo and UDP port 7 and resolves UDP port 53 with Go's resolver. With
// -ppp it speaks PPP instead (LCP/IPCP/VJHC + TCP echo/daytime/HTTP peer).
package main

import (
	"flag"
	"fmt"
	"io"
	"log"
	"net"
	"os"
	"os/signal"
	"syscall"
)

// envOr returns the environment value for name, or def when unset or empty.
// Lab addresses come from the environment (or -peer/-ip flags), never from
// baked-in defaults; the fallback is an RFC 5737 documentation address.
func envOr(name, def string) string {
	if v := os.Getenv(name); v != "" {
		return v
	}
	return def
}

func main() {
	listen := flag.String("listen", "", "TCP address to listen on (host:port)")
	dev := flag.String("dev", "", "serial device or FIFO to open instead")
	pcapFile := flag.String("pcap", "", "write a raw-IP pcap here")
	peerAddr := flag.String("peer", envOr("A2_GATEWAY_IP", "192.0.2.1"), "our address (the gateway); env A2_GATEWAY_IP")
	appleAddr := flag.String("ip", envOr("A2_APPLE_IP", "192.0.2.2"), "the Apple's address; env A2_APPLE_IP")
	mtu := flag.Int("mtu", 576, "link MTU (240..576)")
	tunName := flag.String("tun", "", "route raw IPv4 through this Linux TUN interface (needs CAP_NET_ADMIN); empty = the built-in zero-root peer")
	pppMode := flag.Bool("ppp", false, "speak PPP (RFC 1661/1662/1332 + VJHC) instead of SLIP")
	flag.Parse()

	if *listen == "" && *dev == "" {
		fmt.Fprintln(os.Stderr, "a2slipd: give -listen <host:port> or -dev <path>")
		flag.Usage()
		os.Exit(2)
	}
	peer := net.ParseIP(*peerAddr).To4()
	apple := net.ParseIP(*appleAddr).To4()
	if peer == nil || apple == nil {
		fmt.Fprintln(os.Stderr, "a2slipd: -peer and -ip must be IPv4 addresses")
		os.Exit(2)
	}
	var tunDev *os.File
	if *tunName != "" {
		f, err := openTUN(*tunName)
		if err != nil {
			log.Fatalf("a2slipd: %v", err)
		}
		tunDev = f
		log.Printf("a2slipd: routing raw IPv4 via the %s TUN (bring it up with scripts/a2slipd-nat-helper.sh)", *tunName)
	}
	cfg := slipbridgeConfig(peer, apple, *mtu, *pcapFile)
	p := slipbridgeNew(cfg)

	sig := make(chan os.Signal, 1)
	signal.Notify(sig, syscall.SIGINT, syscall.SIGTERM)
	go func() {
		<-sig
		s := p.Stats()
		fmt.Fprintf(os.Stderr, "a2slipd: frames=%d rx=%d tx=%d crc=%d dropped=%d icmp=%d/%d udp=%d/%d dns=%d vj=%d/%d panics=%d flow=%d/%d\n",
			s.Frames, s.RXPackets, s.TXPackets, s.CRCErrors, s.Dropped, s.ICMPIn, s.ICMPOut,
			s.UDPIn, s.UDPOut, s.DNSIn, s.VJCompressed, s.VJUncompressed, s.Panics,
			s.FlowOff, s.FlowOn)
		os.Exit(0)
	}()

	if *dev != "" {
		f, err := os.OpenFile(*dev, os.O_RDWR, 0)
		if err != nil {
			log.Fatalf("a2slipd: open %s: %v", *dev, err)
		}
		log.Printf("a2slipd: bridging %s as %s <-> %s", *dev, peer, apple)
		if tunDev != nil {
			if err := slipbridgeNewTunPump(f, tunDev, p).Run(); err != nil && err != slipbridgeErrClosed {
				log.Fatalf("a2slipd: %v", err)
			}
			return
		}
		if *pppMode {
			if err := servePPPDev(f, p); err != nil && err != io.EOF {
				log.Fatalf("a2slipd: %v", err)
			}
			return
		}
		if err := serveBridge(f, p); err != nil && err != io.EOF {
			log.Fatalf("a2slipd: %v", err)
		}
		return
	}

	ln, err := net.Listen("tcp", *listen)
	if err != nil {
		log.Fatalf("a2slipd: listen %s: %v", *listen, err)
	}
	log.Printf("a2slipd: listening on %s as %s <-> %s", ln.Addr(), peer, apple)
	for {
		c, err := ln.Accept()
		if err != nil {
			log.Printf("a2slipd: accept: %v", err)
			continue
		}
		go func() {
			log.Printf("a2slipd: %s connected", c.RemoteAddr())
			if tunDev != nil {
				if err := slipbridgeNewTunPump(c, tunDev, p).Run(); err != nil && err != slipbridgeErrClosed {
					log.Printf("a2slipd: %s: %v", c.RemoteAddr(), err)
				}
			} else if *pppMode {
				if err := servePPP(c, p); err != nil && err != io.EOF {
					log.Printf("a2slipd: %s: %v", c.RemoteAddr(), err)
				}
			} else if err := serveBridge(c, p); err != nil && err != io.EOF {
				log.Printf("a2slipd: %s: %v", c.RemoteAddr(), err)
			}
			_ = c.Close()
		}()
	}
}
