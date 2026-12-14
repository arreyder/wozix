// pollgw is the gateway scripts/check-direct-poll.py runs: internal/netgw on stdin and stdout,
// connections and listeners on 127.0.0.1 only. It exists because cmd/a2netgw has no switch for
// inbound listeners (A2-961).
package main

import (
	"io"
	"log"
	"net"
	"os"
	"strconv"
	"syscall"

	"apple2-lab/internal/netgw"
)

type link struct {
	io.Reader
	io.Writer
}

func (link) Close() error { return nil }

// A fixture may pass a bound socket. Keep it reserved until the guest
// requests the matching address, then activate that same socket.
func reservedListener(file *os.File) func(string) (net.Listener, error) {
	return func(address string) (net.Listener, error) {
		if file != nil {
			fd := int(file.Fd())
			bound, err := syscall.Getsockname(fd)
			if err != nil {
				return nil, err
			}
			ipv4, ok := bound.(*syscall.SockaddrInet4)
			if !ok || ipv4.Addr != [4]byte{127, 0, 0, 1} {
				return nil, syscall.EINVAL
			}
			if address == net.JoinHostPort("127.0.0.1", strconv.Itoa(ipv4.Port)) {
				if err := syscall.Listen(fd, 4); err != nil {
					return nil, err
				}
				ln, err := net.FileListener(file)
				if err == nil {
					file.Close()
					file = nil
				}
				return ln, err
			}
		}
		return net.Listen("tcp", address)
	}
}

func main() {
	cfg := netgw.Config{
		Policy:      netgw.Policy{Allow: []netgw.Rule{{CIDR: "127.0.0.1/32"}}},
		AllowListen: true,
		MaxCredit:   1,
	}
	if len(os.Args) == 2 {
		fd, err := strconv.Atoi(os.Args[1])
		if err != nil {
			log.Fatal(err)
		}
		file := os.NewFile(uintptr(fd), "reserved listener")
		defer file.Close()
		cfg.ListenTCP = reservedListener(file)
	}
	g := netgw.New(cfg)
	defer g.Close()
	if err := g.Serve(link{os.Stdin, os.Stdout}); err != nil && err != io.EOF {
		log.Fatal(err)
	}
}
