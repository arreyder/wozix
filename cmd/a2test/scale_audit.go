package main

import (
	"encoding/hex"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"strings"
	"sync"

	"apple2-lab/internal/netgw"
)

const scaleFrameLimit = 4096

type scaleWireFrame struct {
	Direction string `json:"direction"`
	PID       byte   `json:"pid"`
	Sequence  uint16 `json:"sequence"`
	Command   string `json:"command"`
	Conn      byte   `json:"conn"`
	Epoch     uint32 `json:"epoch"`
	Payload   string `json:"payload_hex"`
}

type scalePeer struct {
	ReceivedBytes int    `json:"bytes_received"`
	EchoedBytes   int64  `json:"bytes_echoed"`
	Prefix        string `json:"received_prefix_hex"`
	EOF           bool   `json:"read_eof"`
	Error         string `json:"error,omitempty"`
}

type scaleEvidence struct {
	Wire          []scaleWireFrame `json:"frames"`
	InvalidFrames int              `json:"invalid_frames"`
	OmittedFrames int              `json:"omitted_frames"`
	PeerAccepted  int              `json:"peer_accepted"`
	Peers         []scalePeer      `json:"completed_peers"`
}

type scaleRecorder struct {
	mu sync.Mutex
	scaleEvidence
}

func (s scaleEvidence) verifyPeers() error {
	x, y := 0, 0
	for _, peer := range s.Peers {
		if !peer.EOF || peer.EchoedBytes != 1 || peer.ReceivedBytes != 1 {
			return fmt.Errorf("peer did not echo one byte followed by EOF: %+v", peer)
		}
		switch peer.Prefix {
		case "58":
			x++
		case "59":
			y++
		default:
			return fmt.Errorf("peer received an unexpected byte %s", peer.Prefix)
		}
	}
	if s.PeerAccepted != 9 || x != 8 || y != 1 {
		return fmt.Errorf("peer proof: %d accepts and %d X / %d Y with EOF, want 9 and 8 / 1",
			s.PeerAccepted, x, y)
	}
	return nil
}

func (r *scaleRecorder) snapshot() scaleEvidence {
	r.mu.Lock()
	defer r.mu.Unlock()
	result := r.scaleEvidence
	result.Wire = append([]scaleWireFrame{}, result.Wire...)
	result.Peers = append([]scalePeer{}, result.Peers...)
	return result
}

type scaleSerial struct {
	io.ReadWriteCloser
	audit   *scaleRecorder
	in, out netgw.Decoder
}

func (s *scaleSerial) Read(p []byte) (int, error) {
	n, err := s.ReadWriteCloser.Read(p)
	s.record(&s.in, "request", p[:n])
	return n, err
}

func (s *scaleSerial) Write(p []byte) (int, error) {
	n, err := s.ReadWriteCloser.Write(p)
	s.record(&s.out, "reply", p[:n])
	return n, err
}

func (s *scaleSerial) record(decoder *netgw.Decoder, direction string, data []byte) {
	for _, b := range data {
		frame, err := decoder.Feed(b)
		if frame == nil && err == nil {
			continue
		}
		s.audit.mu.Lock()
		switch {
		case err != nil:
			s.audit.InvalidFrames++
		case len(s.audit.Wire) >= scaleFrameLimit:
			s.audit.OmittedFrames++
		default:
			s.audit.Wire = append(s.audit.Wire, scaleWireFrame{
				Direction: direction, PID: frame.Pid, Sequence: frame.Seq,
				Command: string(frame.Cmd & 0x7f), Conn: frame.Conn, Epoch: frame.Epoch,
				Payload: hex.EncodeToString(frame.Payload),
			})
		}
		s.audit.mu.Unlock()
	}
}

type scalePayload struct {
	size   int
	prefix [16]byte
}

func (p *scalePayload) Write(data []byte) (int, error) {
	if p.size < len(p.prefix) {
		copy(p.prefix[p.size:], data)
	}
	p.size += len(data)
	return len(data), nil
}

func (r *scaleRecorder) echo(c *net.TCPConn) {
	var rx scalePayload
	n, err := io.Copy(c, io.TeeReader(c, &rx))
	result := scalePeer{
		ReceivedBytes: rx.size, EchoedBytes: n,
		Prefix: hex.EncodeToString(rx.prefix[:min(rx.size, len(rx.prefix))]), EOF: err == nil,
	}
	if err != nil {
		result.Error = err.Error()
	}
	r.mu.Lock()
	r.Peers = append(r.Peers, result)
	r.mu.Unlock()
}

// The audit copies the existing case and adds an independent observation.
// An extended run is diagnostic only and never changes the acceptance case.
func runScaleAudit(report, disk string, frames int) int {
	for _, c := range emuCases {
		if c.Name != "maux-tcp-scale" {
			continue
		}
		if frames != 0 && frames < c.Frames {
			fmt.Fprintln(os.Stderr, "scale-audit: --frames must be at least the acceptance budget")
			return 2
		}
		if frames > c.Frames {
			c.Frames = frames
			var env []string
			for _, item := range c.Env {
				if !strings.HasPrefix(item, "A2_POST_FRAMES=") {
					env = append(env, item)
				}
			}
			c.Env = env
		}
		c.Disk, c.TCPGW = disk, "scale-audit"
		base := p("build", "emu")
		if err := os.MkdirAll(base, 0o755); err != nil {
			fmt.Fprintln(os.Stderr, err)
			return 1
		}
		dir, err := os.MkdirTemp(base, "scale-audit-")
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			return 1
		}
		result := runCaseAt(c, nil, filepath.Join(dir, "mame"))
		if result.ScaleAudit != nil {
			if err := result.ScaleAudit.verifyPeers(); err != nil {
				result.Status, result.Pass = "fail", false
				result.Detail = strings.TrimPrefix(result.Detail+"; "+err.Error(), "; ")
			}
		}
		if report == "" {
			report = filepath.Join(dir, "scale-audit.json")
		}
		writeJSON(report, result)
		fmt.Printf("%s %s %s\n", result.Status, report, result.Detail)
		if result.Pass {
			return 0
		}
		return 1
	}
	fmt.Fprintln(os.Stderr, "scale-audit: maux-tcp-scale case missing")
	return 1
}
