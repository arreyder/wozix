// pollgw is the gateway scripts/check-direct-poll.py runs: internal/netgw on stdin and stdout,
// connections and listeners on 127.0.0.1 only. It exists because cmd/a2netgw has no switch for
// inbound listeners (A2-961).
package main

import (
	"io"
	"log"
	"os"

	"apple2-lab/internal/netgw"
)

type link struct {
	io.Reader
	io.Writer
}

func (link) Close() error { return nil }

func main() {
	g := netgw.New(netgw.Config{
		Policy:      netgw.Policy{Allow: []netgw.Rule{{CIDR: "127.0.0.1/32"}}},
		AllowListen: true,
		MaxCredit:   1,
	})
	defer g.Close()
	if err := g.Serve(link{os.Stdin, os.Stdout}); err != nil && err != io.EOF {
		log.Fatal(err)
	}
}
