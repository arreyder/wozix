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
// lets that finish, and later copies land intact even when earlier ones do not
// (A2-694; see ServeWith).
//
// A2-713: two copies were not enough. The run's disk-image tap showed every
// frame the host built reached the guest's serial path (rx+CRC equals the
// physical copies), but byte-level loss inside a copy only ever failed the
// CRC -- the longer the frame, the likelier it died, and the 73-byte DNS
// reply failed in all 8 copies across four boots while 32-byte ICMP replies
// often survived. The guest services its 6551 between long kernel stretches
// (tap/disk writes, scan storms), so each copy is an independent lottery:
// four copies spaced 200 ms apart give the short and the long reply the same
// odds, and the wider lead clears the request's own tap write. The total
// spread stays inside the tools' 1800-tick reply windows at the harness's
// ~14x guest/real clock.
const (
	replyLeadIn = 150 * time.Millisecond
	replyCopies = 3
)

func slipbridgeNewTunPump(link, tun io.ReadWriter, p *slipbridge.Peer) *slipbridge.TunPump {
	return slipbridge.NewTunPump(link, tun, p)
}

var slipbridgeErrClosed = slipbridge.ErrClosed
