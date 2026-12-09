package slipbridge

// RFC 1661/1662/1332 PPP peer for a2slipd (A2-714): the host end of the same
// wire os/maux/netd/ppp_core.c speaks, so the C core and this Go peer can be
// driven against each other byte-for-byte on HOST with no serial device.
//
//	Framing   RFC 1662: FLAG 7E, ESC 7D^20, FF03 addr/ctrl (tolerant
//	          receive: absent addr/ctrl and 1-byte PFC protocol accepted),
//	          reflected FCS-16 (residual 0xF0B8), async escape of FLAG/ESC
//	          and control bytes < 0x20.
//	LCP       ConfReq/Ack/Nak/Rej (MRU + ACCM only, mirroring ppp_core.c),
//	          EchoReq/Reply, TermReq/Ack, CodeRej counted.
//	IPCP      IP-Address (0.0.0.0 request -> Nak with the Apple address),
//	          primary DNS (0 -> Nak with the peer address), and the RFC 1144
//	          VJHC option 0x002D. VJHC compression of outbound TCP is on
//	          only once the option is Acked in both directions.
//
// Protocols 0x0021 (IPv4), 0x002D/0x002F (VJHC) dispatch into the existing
// Peer (ICMP, UDP/DNS, TCP), exactly like the SLIP types do.

import (
	"encoding/binary"
	"errors"
	"io"
	"net"
)

const (
	PPPProtoIP    = 0x0021
	PPPProtoVJHC  = 0x002D
	PPPProtoVJHCU = 0x002F
	PPPProtoIPCP  = 0x8021
	PPPProtoLCP   = 0xC021
)

const (
	pppConfReq = 1
	pppConfAck = 2
	pppConfNak = 3
	pppConfRej = 4
	pppTermReq = 5
	pppTermAck = 6
	pppCodeRej = 7
	pppEchoReq = 9
	pppEchoRep = 10
)

const (
	pppOptMRU    = 1
	pppOptACCM   = 2
	pppOptIPAddr = 3
	pppOptDNS1   = 129
	pppOptComp   = 2
	pppVJHCValue = 0x002D
)

const pppOurMRU = 576

// pppFCS is the reflected ones-complement FCS-16 ppp_core.c uses:
// start 0xFFFF, per byte reflected poly 0x8408, caller complements.
func pppFCS(data []byte) uint16 {
	fcs := uint16(0xFFFF)
	for _, b := range data {
		fcs ^= uint16(b)
		for i := 0; i < 8; i++ {
			if fcs&1 != 0 {
				fcs = (fcs >> 1) ^ 0x8408
			} else {
				fcs >>= 1
			}
		}
	}
	return fcs
}

func pppFrameGood(body []byte) bool {
	if len(body) < 3 {
		return false
	}
	return pppFCS(body) == 0xF0B8
}

// pppEncode frames one packet: FLAG FF03 proto info fcs FLAG, escaping
// FLAG/ESC and control bytes.
func pppEncode(proto uint16, info []byte) []byte {
	raw := make([]byte, 0, len(info)+6)
	raw = append(raw, 0xFF, 0x03, byte(proto>>8), byte(proto))
	raw = append(raw, info...)
	f := pppFCS(raw) ^ 0xFFFF
	raw = append(raw, byte(f), byte(f>>8))
	out := make([]byte, 0, len(raw)+2)
	out = append(out, Flag)
	for _, b := range raw {
		if b == Flag || b == Esc || b < 0x20 {
			out = append(out, Esc, b^EscXor)
		} else {
			out = append(out, b)
		}
	}
	return append(out, Flag)
}

// pppDecodeBody verifies the FCS and splits addr/ctrl + protocol (1- or
// 2-byte) from info. Tolerant-receive mirrors ppp_frame_decode in C.
func pppDecodeBody(body []byte) (uint16, []byte, bool) {
	if !pppFrameGood(body) {
		return 0, nil, false
	}
	b := body[:len(body)-2]
	off := 0
	if len(b) >= 2 && b[0] == 0xFF && b[1] == 0x03 {
		off = 2
	}
	if off >= len(b) {
		return 0, nil, false
	}
	var proto uint16
	if b[off]&0x01 != 0 {
		proto = uint16(b[off])
		off++
	} else {
		if off+2 > len(b) {
			return 0, nil, false
		}
		proto = binary.BigEndian.Uint16(b[off : off+2])
		off += 2
	}
	return proto, b[off:], true
}

// PPPDecoder reassembles framed packets from a byte stream.
type PPPDecoder struct {
	buf      []byte
	esc      bool
	overflow bool
	Frames   uint64
	CRCErr   uint64
	Oversize uint64
	Resyncs  uint64
}

var ErrPPPBadFrame = errors.New("slipbridge: dropped a bad PPP frame")

const pppMaxFrame = 576

// Feed consumes one byte: (proto,info,nil) on a good frame, (0,nil,nil)
// when more bytes are needed, ErrPPPBadFrame on a bad/oversize frame.
func (d *PPPDecoder) Feed(b byte) (uint16, []byte, error) {
	if b == Flag {
		var proto uint16
		var info []byte
		var err error
		switch {
		case d.overflow:
			d.Oversize++
			d.Resyncs++
			err = ErrPPPBadFrame
		case len(d.buf) >= 3:
			p, inf, ok := pppDecodeBody(d.buf)
			if ok {
				proto, info = p, inf
				d.Frames++
			} else {
				d.CRCErr++
				err = ErrPPPBadFrame
			}
		case len(d.buf) > 0:
			d.Resyncs++
			err = ErrPPPBadFrame
		}
		d.buf = d.buf[:0]
		d.esc = false
		d.overflow = false
		if err != nil {
			return 0, nil, err
		}
		if info == nil {
			info = []byte{}
		}
		return proto, info, nil
	}
	if d.esc {
		d.esc = false
		b ^= EscXor
	} else if b == Esc {
		d.esc = true
		return 0, nil, nil
	}
	if d.overflow {
		return 0, nil, nil
	}
	if len(d.buf) < pppMaxFrame {
		d.buf = append(d.buf, b)
	} else {
		d.overflow = true
	}
	return 0, nil, nil
}

// ---- PPP session state (mirrors ppp_core.c's minimal FSM) ----

type pppState struct {
	// LCP
	lcpLocalAck, lcpPeerAck bool
	lcpID, lcpLastReq       byte
	omitMRU, omitACCM       bool
	ourMRU                  uint16
	peerMRU                 uint16
	codeRej                 uint64

	// IPCP
	ipcpLocalAck, ipcpPeerAck bool
	ipcpID, ipcpLastReq       byte
	omitVJHC                  bool
	vjhcLocal, vjhcPeer       bool
	ourIP, ourDNS             net.IP
	peerIP, peerDNS           net.IP
	ipcpStarted               bool
	stopped                   bool
}

func newPPPState(cfg Config) *pppState {
	return &pppState{
		lcpID:  1,
		ourMRU: pppOurMRU,
		ipcpID: 1,
		ourIP:  append(net.IP(nil), cfg.Peer...),
		ourDNS: append(net.IP(nil), cfg.Peer...),
	}
}

func (s *pppState) lcpOpen() bool  { return s.lcpLocalAck && s.lcpPeerAck }
func (s *pppState) up() bool       { return s.lcpOpen() && s.ipcpLocalAck && s.ipcpPeerAck }
func (s *pppState) vjhcBoth() bool { return s.vjhcLocal && s.vjhcPeer }

func (s *pppState) reset() {
	keepID := s.lcpID
	keepIPCP := s.ipcpID
	ourIP, ourDNS := s.ourIP, s.ourDNS
	*s = *newPPPState(Config{Peer: ourIP})
	s.lcpID, s.ipcpID = keepID, keepIPCP
	s.ourIP, s.ourDNS = ourIP, ourDNS
	s.stopped = true
}

// pppOut is one framed packet to write to the link.
type pppOut struct {
	proto uint16
	info  []byte
}

func putOpt(d []byte, typ byte, val []byte) []byte {
	d = append(d, typ, byte(len(val)+2))
	return append(d, val...)
}

func optMRU(mru uint16) []byte {
	v := []byte{byte(mru >> 8), byte(mru)}
	return putOpt(nil, pppOptMRU, v)
}

func optACCM(a uint32) []byte {
	v := []byte{byte(a >> 24), byte(a >> 16), byte(a >> 8), byte(a)}
	return putOpt(nil, pppOptACCM, v)
}

func optIP(typ byte, ip net.IP) []byte {
	return putOpt(nil, typ, []byte(ip.To4()))
}

func optVJHC() []byte {
	return putOpt(nil, pppOptComp, []byte{0x00, 0x2D, 0x0F, 0x01})
}

func confPacket(code, id byte, opts []byte) []byte {
	d := make([]byte, 4, 4+len(opts))
	d[0] = code
	d[1] = id
	binary.BigEndian.PutUint16(d[2:4], uint16(4+len(opts)))
	return append(d, opts...)
}

// eachOpt walks options;16-bit-safe bounds mirror the C evaluator.
func eachOpt(opts []byte, fn func(typ byte, val []byte) bool) bool {
	for i := 0; i+2 <= len(opts); {
		olen := int(opts[i+1])
		if olen < 2 || i+olen > len(opts) {
			return false
		}
		if !fn(opts[i], opts[i+2:i+olen]) {
			return false
		}
		i += olen
	}
	return true
}

func (s *pppState) lcpConfReq() []byte {
	var opts []byte
	if !s.omitMRU {
		opts = append(opts, optMRU(s.ourMRU)...)
	}
	if !s.omitACCM {
		opts = append(opts, optACCM(0)...)
	}
	d := confPacket(pppConfReq, s.lcpID, opts)
	s.lcpLastReq = s.lcpID
	s.lcpID++
	return d
}

func (s *pppState) ipcpConfReq() []byte {
	opts := optIP(pppOptIPAddr, s.ourIP)
	opts = append(opts, optIP(pppOptDNS1, s.ourDNS)...)
	if !s.omitVJHC {
		opts = append(opts, optVJHC()...)
	}
	d := confPacket(pppConfReq, s.ipcpID, opts)
	s.ipcpLastReq = s.ipcpID
	s.ipcpID++
	s.ipcpStarted = true
	return d
}

// afterLCPProgress returns an IPCP Configure-Request frame the first time
// LCP completes in both directions.
func (s *pppState) afterLCPProgress() []pppOut {
	if s.lcpOpen() && !s.ipcpStarted && !s.stopped {
		return []pppOut{{proto: PPPProtoIPCP, info: s.ipcpConfReq()}}
	}
	return nil
}

func parseConf(info []byte) (code, id byte, opts []byte, ok bool) {
	if len(info) < 4 {
		return 0, 0, nil, false
	}
	plen := int(binary.BigEndian.Uint16(info[2:4]))
	if plen < 4 || plen > len(info) {
		return 0, 0, nil, false
	}
	return info[0], info[1], info[4:plen], true
}

func (s *pppState) lcpInput(info []byte) []pppOut {
	code, id, opts, ok := parseConf(info)
	if !ok {
		return nil
	}
	switch code {
	case pppConfReq:
		var ackOpts, rejOpts []byte
		if !eachOpt(opts, func(typ byte, val []byte) bool {
			switch {
			case typ == pppOptMRU && len(val) == 2:
				s.peerMRU = binary.BigEndian.Uint16(val)
				ackOpts = append(ackOpts, putOpt(nil, typ, val)...)
			case typ == pppOptACCM && len(val) == 4:
				ackOpts = append(ackOpts, putOpt(nil, typ, val)...)
			default:
				rejOpts = append(rejOpts, putOpt(nil, typ, val)...)
			}
			return true
		}) {
			return nil // malformed option stream: drop, as ppp_core.c does
		}
		if len(rejOpts) > 0 {
			return []pppOut{{PPPProtoLCP, confPacket(pppConfRej, id, rejOpts)}}
		}
		s.lcpPeerAck = true
		out := []pppOut{{PPPProtoLCP, confPacket(pppConfAck, id, ackOpts)}}
		return append(out, s.afterLCPProgress()...)
	case pppConfAck:
		if id == s.lcpLastReq {
			s.lcpLocalAck = true
		}
		return s.afterLCPProgress()
	case pppConfNak:
		eachOpt(opts, func(typ byte, val []byte) bool {
			if typ == pppOptMRU && len(val) == 2 {
				s.ourMRU = binary.BigEndian.Uint16(val)
			}
			return true
		})
		if !s.stopped {
			return []pppOut{{PPPProtoLCP, s.lcpConfReq()}}
		}
	case pppConfRej:
		eachOpt(opts, func(typ byte, val []byte) bool {
			switch typ {
			case pppOptMRU:
				s.omitMRU = true
			case pppOptACCM:
				s.omitACCM = true
			}
			return true
		})
		if !s.stopped {
			return []pppOut{{PPPProtoLCP, s.lcpConfReq()}}
		}
	case pppTermReq:
		ack := confPacket(pppTermAck, id, nil)
		s.reset()
		return []pppOut{{PPPProtoLCP, ack}}
	case pppTermAck:
		s.reset()
	case pppEchoReq:
		d := make([]byte, 4, len(info))
		d[0] = pppEchoRep
		d[1] = id
		binary.BigEndian.PutUint16(d[2:4], uint16(len(info)))
		d = append(d, info[4:]...)
		return []pppOut{{PPPProtoLCP, d}}
	case pppEchoRep:
		// counted by the caller via stats if desired; nothing to send
	case pppCodeRej:
		s.codeRej++
	}
	return nil
}

func (s *pppState) ipcpInput(info []byte, cfg Config) []pppOut {
	code, id, opts, ok := parseConf(info)
	if !ok {
		return nil
	}
	switch code {
	case pppConfReq:
		var ackOpts, nakOpts, rejOpts []byte
		if !eachOpt(opts, func(typ byte, val []byte) bool {
			switch {
			case typ == pppOptIPAddr && len(val) == 4:
				ip := net.IP(append([]byte(nil), val...))
				if ip.Equal(net.IPv4zero) {
					s.peerIP = append(net.IP(nil), cfg.IP...)
					nakOpts = append(nakOpts, optIP(pppOptIPAddr, cfg.IP)...)
				} else {
					s.peerIP = append(net.IP(nil), ip...)
					ackOpts = append(ackOpts, putOpt(nil, typ, val)...)
				}
			case typ == pppOptDNS1 && len(val) == 4:
				ip := net.IP(append([]byte(nil), val...))
				if ip.Equal(net.IPv4zero) {
					s.peerDNS = append(net.IP(nil), cfg.Peer...)
					nakOpts = append(nakOpts, optIP(pppOptDNS1, cfg.Peer)...)
				} else {
					s.peerDNS = append(net.IP(nil), ip...)
					ackOpts = append(ackOpts, putOpt(nil, typ, val)...)
				}
			case typ == pppOptComp && len(val) >= 4 &&
				binary.BigEndian.Uint16(val[0:2]) == pppVJHCValue:
				s.vjhcPeer = true
				ackOpts = append(ackOpts, putOpt(nil, typ, val)...)
			default:
				rejOpts = append(rejOpts, putOpt(nil, typ, val)...)
			}
			return true
		}) {
			return nil
		}
		if len(rejOpts) > 0 {
			return []pppOut{{PPPProtoIPCP, confPacket(pppConfRej, id, rejOpts)}}
		}
		if len(nakOpts) > 0 {
			return []pppOut{{PPPProtoIPCP, confPacket(pppConfNak, id, nakOpts)}}
		}
		s.ipcpPeerAck = true
		return []pppOut{{PPPProtoIPCP, confPacket(pppConfAck, id, ackOpts)}}
	case pppConfAck:
		if id == s.ipcpLastReq {
			s.ipcpLocalAck = true
			if !s.omitVJHC {
				s.vjhcLocal = true
			}
		}
	case pppConfNak:
		eachOpt(opts, func(typ byte, val []byte) bool {
			switch typ {
			case pppOptIPAddr:
				if len(val) == 4 {
					s.ourIP = append(net.IP(nil), val...)
				}
			case pppOptDNS1:
				if len(val) == 4 {
					s.ourDNS = append(net.IP(nil), val...)
				}
			}
			return true
		})
		if !s.stopped {
			return []pppOut{{PPPProtoIPCP, s.ipcpConfReq()}}
		}
	case pppConfRej:
		eachOpt(opts, func(typ byte, val []byte) bool {
			if typ == pppOptComp {
				s.omitVJHC = true
				s.vjhcLocal = false
			}
			return true
		})
		if !s.stopped {
			return []pppOut{{PPPProtoIPCP, s.ipcpConfReq()}}
		}
	case pppTermReq:
		ack := confPacket(pppTermAck, id, nil)
		s.reset()
		return []pppOut{{PPPProtoIPCP, ack}}
	case pppTermAck:
		s.reset()
	}
	return nil
}

// beginSession resets per-session negotiation state for a fresh ServePPP
// connection (a previous Terminate leaves stopped=true; without this the
// peer would never send its IPCP Configure-Request again).
func (s *pppState) beginSession() {
	s.lcpLocalAck, s.lcpPeerAck = false, false
	s.ipcpLocalAck, s.ipcpPeerAck = false, false
	s.vjhcLocal, s.vjhcPeer = false, false
	s.omitMRU, s.omitACCM, s.omitVJHC = false, false, false
	s.ipcpStarted = false
	s.stopped = false
}

// PPPStartFrames is what ServePPP writes before the first inbound frame:
// our LCP Configure-Request.
func (p *Peer) PPPStartFrames() []pppOut {
	p.ppp.beginSession()
	p.compressOut = false
	return []pppOut{{PPPProtoLCP, p.ppp.lcpConfReq()}}
}

// HandlePPP processes one decoded PPP packet and returns frames to write.
func (p *Peer) HandlePPP(proto uint16, info []byte) []pppOut {
	p.stats.Frames++
	var out []pppOut
	switch proto {
	case PPPProtoLCP:
		out = p.ppp.lcpInput(info)
	case PPPProtoIPCP:
		out = p.ppp.ipcpInput(info, p.cfg)
		p.compressOut = p.ppp.vjhcBoth()
	case PPPProtoIP:
		out = p.pppData(TypeIPv4, info)
	case PPPProtoVJHC:
		out = p.pppData(TypeCompTCP, info)
	case PPPProtoVJHCU:
		out = p.pppData(TypeUncompTCP, info)
	default:
		p.stats.Dropped++
		// LCP Code-Reject for an unrecognised code inside LCP/IPCP is
		// handled by the state machines; unknown protocols just drop.
	}
	// Any LCP Terminate reset the session; compression follows IPCP state.
	if p.ppp.stopped {
		p.compressOut = false
	}
	return out
}

// pppData runs one IP/VJHC payload through the existing SLIP-type Handle
// path and maps resulting link frames (primary + queued TCP extras) back
// to PPP protocol ids.
func (p *Peer) pppData(typ byte, info []byte) []pppOut {
	var out []pppOut
	rt, reply, ok := p.handleSafe(typ, info)
	if ok {
		out = append(out, pppOut{proto: slipTypeToPPP(rt), info: reply})
	}
	for len(p.outQ) > 0 {
		f := p.outQ[0]
		p.outQ = p.outQ[1:]
		out = append(out, pppOut{proto: slipTypeToPPP(f.typ), info: f.body})
	}
	return out
}

func slipTypeToPPP(typ byte) uint16 {
	switch typ {
	case TypeCompTCP:
		return PPPProtoVJHC
	case TypeUncompTCP:
		return PPPProtoVJHCU
	default:
		return PPPProtoIP
	}
}

// ServePPP speaks PPP framing over rw (no pacing, no copies: it is used on
// socket transports; the serial device path wraps a PacedWriter via
// ServePPPWith). The SLIP Serve/ServeWith path is untouched.
func ServePPP(rw io.ReadWriter, p *Peer) error {
	return ServePPPWith(rw, p)
}

func ServePPPWith(rw io.ReadWriter, p *Peer) error {
	for _, f := range p.PPPStartFrames() {
		if _, err := rw.Write(pppEncode(f.proto, f.info)); err != nil {
			return err
		}
	}
	dec := &PPPDecoder{}
	buf := make([]byte, 1024)
	for {
		n, err := rw.Read(buf)
		for i := 0; i < n; i++ {
			proto, info, ferr := dec.Feed(buf[i])
			switch {
			case ferr == ErrPPPBadFrame:
				p.LinkError()
			case ferr != nil:
				return ferr
			case info != nil:
				for _, f := range p.HandlePPP(proto, info) {
					if _, werr := rw.Write(pppEncode(f.proto, f.info)); werr != nil {
						return werr
					}
				}
			}
		}
		if err != nil {
			if err == io.EOF {
				return nil
			}
			return err
		}
	}
}
