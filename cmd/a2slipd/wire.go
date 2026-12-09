package main

import (
	"io"
	"os"
	"time"

	"apple2-lab/internal/slipbridge"
)

// slipbridgeConfig builds the peer config, opening the pcap file when asked.
func slipbridgeConfig(peer, apple []byte, mtu int, pcapFile string) slipbridge.Config {
	cfg := slipbridge.Config{
		IP:   append([]byte(nil), apple...),
		Peer: append([]byte(nil), peer...),
		MTU:  mtu,
	}
	if pcapFile != "" {
		if f, err := os.Create(pcapFile); err == nil {
			cfg.Pcap = f
		}
	}
	return cfg
}

func slipbridgeNew(cfg slipbridge.Config) *slipbridge.Peer { return slipbridge.New(cfg) }

// servePPP speaks PPP framing (-ppp mode, A2-714). Over a socket there is
// no pacing; over a serial device the writer is paced like SLIP replies.
func servePPP(rw io.ReadWriter, p *slipbridge.Peer) error {
	return slipbridge.ServePPP(rw, p)
}

func servePPPDev(rw io.ReadWriter, p *slipbridge.Peer) error {
	return slipbridge.ServePPPWith(struct {
		io.Reader
		io.Writer
	}{rw, slipbridge.NewPacedWriter(rw)}, p)
}

// serveBridge is the one place the Apple-facing byte stream is written: the
// reply bytes go out through a PacedWriter so the 6551's one-byte receive
// register is never overrun by a contiguous burst (A2-692; see PaceGap).
func serveBridge(rw io.ReadWriter, p *slipbridge.Peer) error {
	return slipbridge.ServeWith(struct {
		io.Reader
		io.Writer
	}{rw, slipbridge.NewPacedWriter(rw)}, p, replyLeadIn, replyCopies)
}

// The Apple's reply window: its own write() is still draining when the frame
// reaches us, and the card's receive register is one byte deep. A lead-in
// lets that finish, and a second copy lands intact even if the first does not
// (A2-694; see ServeWith).
const (
	replyLeadIn = 100 * time.Millisecond
	replyCopies = 2
)

func slipbridgeNewTunPump(link, tun io.ReadWriter, p *slipbridge.Peer) *slipbridge.TunPump {
	return slipbridge.NewTunPump(link, tun, p)
}

var slipbridgeErrClosed = slipbridge.ErrClosed
