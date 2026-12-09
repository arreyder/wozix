package main

import (
	"io"
	"os"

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

func serveBridge(rw io.ReadWriter, p *slipbridge.Peer) error { return slipbridge.Serve(rw, p) }

func slipbridgeNewTunPump(link, tun io.ReadWriter, p *slipbridge.Peer) *slipbridge.TunPump {
	return slipbridge.NewTunPump(link, tun, p)
}

var slipbridgeErrClosed = slipbridge.ErrClosed
