// a2netgw: serial network gateway for Apple II programs (internal/netgw).
// Listens for the emulator's (or a serial adapter's) byte stream and serves
// FujiNet network-device commands over it.
//
//	a2netgw -listen 127.0.0.1:PORT      (MAME's live profile connects here)
package main

import (
	"flag"
	"log"
	"net"

	"apple2-lab/internal/netgw"
)

func main() {
	addr := flag.String("listen", "127.0.0.1:6502", "TCP address to listen on")
	verbose := flag.Bool("v", false, "log requests")
	flag.Parse()
	l, err := net.Listen("tcp", *addr)
	if err != nil {
		log.Fatal(err)
	}
	log.Printf("a2netgw listening on %s", l.Addr())
	for {
		c, err := l.Accept()
		if err != nil {
			log.Fatal(err)
		}
		d := &netgw.Device{}
		if *verbose {
			d.Log = log.Printf
		}
		go func() {
			defer c.Close()
			log.Printf("connection from %s ended: %v", c.RemoteAddr(), d.Serve(c))
		}()
	}
}
