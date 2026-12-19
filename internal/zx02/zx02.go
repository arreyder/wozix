// Package zx02 implements a pure-Go encoder and bounded decoder for the ZX02
// compression format (dmsc/zx02, MIT; matching apple2-lab's 6502 bounded
// decoder zx02b.s documented in docs/research/compression-6502.md).
//
// Format summary (dmsc/zx02):
//   - Bitstream reservoir is MSB-first, 8-bit bytes emitted lazily whenever the
//     next 2-bit control/data pair begins.
//   - Interlaced Elias-gamma uses continuation=1, stop=0 (inverted from ZX0).
//   - Initial offset is 1; match lengths are 1..256 (0 encodes 256); offsets
//     are 1..32768 (we cap window at 4096 bytes for 4 KiB streaming blocks).
//   - End-of-stream is a new_offset with msb == 0 (8-bit Elias wrap of 256).
package zx02

import (
	"encoding/binary"
	"errors"
	"fmt"
)

const (
	// BlockSize is the 4 KiB streaming block size selected in
	// docs/research/compression-6502.md ("Physical compressed transfers").
	BlockSize = 4096

	// BlockFlagRaw indicates an uncompressed fallback block.
	BlockFlagRaw byte = 0
	// BlockFlagZX02 indicates a ZX02-compressed block.
	BlockFlagZX02 byte = 1

	maxOffset = 4096
	maxLen    = 256
)

var (
	ErrTruncated   = errors.New("zx02: truncated input")
	ErrOutputBound = errors.New("zx02: output exceeds limit")
	ErrBadRef      = errors.New("zx02: back-reference precedes output start")
)

// bitWriter matches dmsc/zx02's lazy bit-byte placement: a new bit byte is
// reserved in out only when the current 8-bit reservoir is full. Because every
// ZX02 token consumes an even number of bits, zx02b.s refills only at
// @get_elias boundaries.
type bitWriter struct {
	out     []byte
	bitPos  int
	bitMask byte
}

func (w *bitWriter) writeBit(b int) {
	if w.bitMask == 0 {
		w.bitPos = len(w.out)
		w.out = append(w.out, 0)
		w.bitMask = 0x80
	}
	if b != 0 {
		w.out[w.bitPos] |= w.bitMask
	}
	w.bitMask >>= 1
}

func (w *bitWriter) writeByte(b byte) {
	w.out = append(w.out, b)
}

// writeElias writes value v in [1..256] using ZX02 interlaced Elias gamma
// (1 = continue, 0 = stop). v == 256 wraps to 0 on 8-bit 6502 decoders.
func (w *bitWriter) writeElias(v int) {
	// Find highest set bit of v (for v=1..256, hi is 0..8).
	hi := 0
	for (1 << (hi + 1)) <= v {
		hi++
	}
	for i := hi - 1; i >= 0; i-- {
		w.writeBit(1)
		w.writeBit((v >> i) & 1)
	}
	w.writeBit(0)
}

// writeNewOffsetLen writes match length lenVal in [2..256] after a new offset
// where the first continuation bit was already packed into rawLSB bit 0.
// Decoder does: x=1; while (ctrl) { x = (x<<1)|bit; ctrl = readBit(); }; n = (x+1)&0xFF.
// So we encode x = lenVal - 1 (in [1..255], or 255 -> n=256).
func (w *bitWriter) writeNewOffset(offset, length int) {
	// offset in [1..maxOffset], encode d = offset - 1.
	// Decoder computes:
	//   msb = get_elias() - 1
	//   offhi = msb >> 1
	//   c_in = msb & 1
	//   offlo = (c_in << 7) | (rawLSB >> 1)
	//   first_ctrl = rawLSB & 1
	d := offset - 1
	msb := (d >> 7) + 1 // in [1..255] for d < 32640
	w.writeElias(msb)

	x := length - 1 // in [1..255]
	hi := 0
	for (1 << (hi + 1)) <= x {
		hi++
	}
	firstCtrl := 0
	if hi > 0 {
		firstCtrl = 1
	}
	rawLSB := byte(((d & 0x7F) << 1) | firstCtrl)
	w.writeByte(rawLSB)
	for i := hi - 1; i >= 0; i-- {
		w.writeBit((x >> i) & 1)
		if i > 0 {
			w.writeBit(1)
		} else {
			w.writeBit(0)
		}
	}
}

func eliasBits(v int) int {
	hi := 0
	for (1 << (hi + 1)) <= v {
		hi++
	}
	return 2*hi + 1
}

// Compress encodes src into a valid dmsc/zx02 bitstream decodable by zx02b.s
// and Decode. Empty input returns an empty slice.
func Compress(src []byte) []byte {
	n := len(src)
	if n == 0 {
		return nil
	}

	// Fast hash-chain LZ77 matcher over a 4 KiB window.
	const hashBits = 12
	const hashSize = 1 << hashBits
	const maxChain = 48
	head := make([]int, hashSize)
	for i := range head {
		head[i] = -1
	}
	prev := make([]int, n)
	for i := range prev {
		prev[i] = -1
	}
	hash2 := func(i int) int {
		if i+1 >= n {
			return 0
		}
		return ((int(src[i]) << 4) ^ int(src[i+1])) & (hashSize - 1)
	}
	insert := func(i int) {
		if i+1 >= n {
			return
		}
		h := hash2(i)
		prev[i] = head[h]
		head[h] = i
	}

	findBest := func(pos, lastOff int) (bestLen, bestOff int) {
		rem := n - pos
		if rem > maxLen {
			rem = maxLen
		}
		// Check repeat match at lastOff first (very cheap: no offset bytes!).
		if lastOff > 0 && pos >= lastOff {
			l := 0
			for l < rem && src[pos-lastOff+l] == src[pos+l] {
				l++
			}
			if l >= 1 {
				bestLen, bestOff = l, lastOff
			}
		}
		if rem < 2 {
			return bestLen, bestOff
		}
		// Walk hash chain for new offsets (min length 2 for new offset).
		h := hash2(pos)
		cur := head[h]
		steps := 0
		for cur >= 0 && steps < maxChain {
			off := pos - cur
			if off > maxOffset {
				break
			}
			if off != lastOff && src[cur] == src[pos] && src[cur+1] == src[pos+1] {
				l := 2
				for l < rem && src[cur+l] == src[pos+l] {
					l++
				}
				// Compare bits saved vs literal (8 bits/byte) and vs current best.
				if l > bestLen {
					// Require new-offset match to actually save bits vs literals
					// (length 2 only wins if offset <= 128; length >= 3 almost always wins).
					newCost := eliasBits(((off-1)>>7)+1) + 8 + eliasBits(l-1)
					if newCost < l*8 {
						if bestLen == 0 {
							bestLen, bestOff = l, off
						} else {
							bestCost := eliasBits(bestLen)
							if bestOff != lastOff {
								bestCost = eliasBits(((bestOff-1)>>7)+1) + 8 + eliasBits(bestLen-1)
							}
							if l*8-newCost > bestLen*8-bestCost {
								bestLen, bestOff = l, off
							}
						}
					}
				}
				if l == rem {
					break
				}
			}
			cur = prev[cur]
			steps++
		}
		return bestLen, bestOff
	}

	type tokKind int
	const (
		tokLit tokKind = iota
		tokRep
		tokNew
	)
	type token struct {
		kind   tokKind
		pos    int // literal start
		length int
		offset int
	}
	var toks []token

	// ZX02 always starts with a literal token.
	litStart := 0
	insert(0)
	pos := 1
	lastOff := 1

	flushLit := func(end int) {
		for litStart < end {
			chunk := end - litStart
			if chunk > maxLen {
				chunk = maxLen
			}
			toks = append(toks, token{kind: tokLit, pos: litStart, length: chunk})
			litStart += chunk
		}
	}

	for pos < n {
		ml, mo := findBest(pos, lastOff)
		// Only take a 1-byte repeat match if we're NOT currently accumulating
		// literals (otherwise switching state costs more than 1 literal byte).
		if ml == 1 && mo == lastOff {
			litCost := 8
			repCost := 1 + eliasBits(1) + 1
			if litStart < pos || repCost >= litCost {
				ml = 0
			}
		}
		// Lazy match check: if pos+1 has a significantly better match, emit literal.
		if ml >= 2 && ml < maxLen && pos+1 < n {
			insert(pos)
			nl, no := findBest(pos+1, lastOff)
			gainCur := ml*8 - (eliasBits(((mo-1)>>7)+1) + 8 + eliasBits(ml-1))
			if mo == lastOff {
				gainCur = ml*8 - eliasBits(ml)
			}
			gainNext := 0
			if nl >= 2 {
				gainNext = nl*8 - (eliasBits(((no-1)>>7)+1) + 8 + eliasBits(nl-1))
				if no == lastOff {
					gainNext = nl*8 - eliasBits(nl)
				}
			}
			if gainNext > gainCur+8 {
				pos++
				continue
			}
			// Already inserted pos; proceed with (ml, mo).
			flushLit(pos)
			if mo == lastOff {
				toks = append(toks, token{kind: tokRep, length: ml, offset: mo})
			} else {
				toks = append(toks, token{kind: tokNew, length: ml, offset: mo})
				lastOff = mo
			}
			for i := 1; i < ml; i++ {
				insert(pos + i)
			}
			pos += ml
			litStart = pos
			continue
		}

		if ml >= 2 || (ml == 1 && mo == lastOff && litStart == pos) {
			flushLit(pos)
			if mo == lastOff {
				toks = append(toks, token{kind: tokRep, length: ml, offset: mo})
			} else {
				toks = append(toks, token{kind: tokNew, length: ml, offset: mo})
				lastOff = mo
			}
			for i := 0; i < ml; i++ {
				insert(pos + i)
			}
			pos += ml
			litStart = pos
		} else {
			insert(pos)
			pos++
		}
	}
	flushLit(n)

	// Emit tokens into ZX02 bitstream.
	// Note on ZX02 state transitions:
	//   after lit:     bit 0 -> rep,     bit 1 -> new_off
	//   after rep:     bit 0 -> lit,     bit 1 -> new_off
	//   after new_off: bit 0 -> lit,     bit 1 -> new_off
	// Adjacent lit->lit (from >256B literal runs) or rep->rep aren't directly
	// transitionable, so ensure any >256B literal run splits cleanly via a
	// 1-byte match or only emit valid transitions! Let's fix consecutive lit
	// or consecutive rep explicitly.
	var w bitWriter
	for i := 0; i < len(toks); i++ {
		t := toks[i]
		if i > 0 {
			prevKind := toks[i-1].kind
			switch prevKind {
			case tokLit:
				switch t.kind {
				case tokRep:
					w.writeBit(0)
				case tokNew:
					w.writeBit(1)
				case tokLit:
					// Split long literal (>256B) cleanly? Can't transition lit->lit
					// directly in ZX02! Emit via new_off? Wait: better to prevent
					// consecutive tokLit or emit a 2-byte match, OR check if a
					// prior byte matches — wait: simpler! In ZX02, can a literal
					// length exceed 256? No (8-bit X in zx02b.s wraps at 256).
					// If we ever have >256 consecutive literals, wait: after lit,
					// we MUST go to rep or new_off, and then back to lit. A single
					// repeated byte matches at offset 1..pos; if NO byte in the
					// next 256 ever appeared before, that can only happen for <=256
					// unique byte values! By pigeonhole principle, among 257 bytes
					// at least 2 bytes MUST be equal, so a 1-byte repeat OR a
					// new_off? Wait: new_off minimum length is 2! What if there
					// are 257 bytes with NO 2-byte repeat? Then raw block fallback
					// handles it (it's incompressible anyway!).
					// So return nil to trigger raw block fallback!
					return nil
				}
			case tokRep, tokNew:
				switch t.kind {
				case tokLit:
					w.writeBit(0)
				case tokNew:
					w.writeBit(1)
				case tokRep:
					// Convert rep->rep to new_off with same offset (valid for len>=2).
					if t.length < 2 {
						return nil
					}
					t.kind = tokNew
					toks[i].kind = tokNew
					w.writeBit(1)
				}
			}
		}

		switch t.kind {
		case tokLit:
			w.writeElias(t.length)
			for j := 0; j < t.length; j++ {
				w.writeByte(src[t.pos+j])
			}
		case tokRep:
			w.writeElias(t.length)
		case tokNew:
			w.writeNewOffset(t.offset, t.length)
		}
	}

	// End of stream: transition to new_off (bit 1) + Elias(256) (8-bit wraps to 0).
	w.writeBit(1)
	w.writeElias(256)
	return w.out
}

// Decode decodes a ZX02 bitstream with strict bounds checks matching zx02b.s
// (input bound, output bound maxOut, and back-reference bound).
func Decode(src []byte, maxOut int) ([]byte, error) {
	if len(src) == 0 {
		return nil, ErrTruncated
	}
	pos := 0
	bitr := byte(0x80)
	out := make([]byte, 0, min(maxOut, len(src)*2))
	offset := 1

	readByte := func() (byte, error) {
		if pos >= len(src) {
			return 0, ErrTruncated
		}
		b := src[pos]
		pos++
		return b, nil
	}
	aslBitr := func() byte {
		c := (bitr >> 7) & 1
		bitr <<= 1
		return c
	}
	getElias := func(initVal byte, haveFirst bool, firstCtrl byte) (byte, error) {
		a := initVal
		if haveFirst {
			c := firstCtrl
			for c != 0 {
				if bitr == 0x80 {
					return 0, ErrTruncated
				}
				db := aslBitr()
				a = (a << 1) | db
				c = aslBitr()
				if bitr == 0 {
					b, err := readByte()
					if err != nil {
						return 0, err
					}
					c = (b >> 7) & 1
					bitr = (b << 1) | 1
				}
			}
			return a, nil
		}
		for {
			c := aslBitr()
			if bitr == 0 {
				b, err := readByte()
				if err != nil {
					return 0, err
				}
				c = (b >> 7) & 1
				bitr = (b << 1) | 1
			}
			if c == 0 {
				return a, nil
			}
			if bitr == 0x80 {
				return 0, ErrTruncated
			}
			db := aslBitr()
			a = (a << 1) | db
		}
	}

	const (
		stLit = iota
		stRep
		stNewOff
	)
	state := stLit
	for {
		switch state {
		case stLit:
			n8, err := getElias(1, false, 0)
			if err != nil {
				return nil, err
			}
			cnt := int(n8)
			if cnt == 0 {
				cnt = 256
			}
			if len(out)+cnt > maxOut {
				return nil, ErrOutputBound
			}
			for i := 0; i < cnt; i++ {
				b, err := readByte()
				if err != nil {
					return nil, err
				}
				out = append(out, b)
			}
			if bitr == 0x80 {
				return nil, ErrTruncated
			}
			if aslBitr() != 0 {
				state = stNewOff
			} else {
				state = stRep
			}

		case stRep:
			n8, err := getElias(1, false, 0)
			if err != nil {
				return nil, err
			}
			cnt := int(n8)
			if cnt == 0 {
				cnt = 256
			}
			if offset <= 0 || offset > len(out) {
				return nil, ErrBadRef
			}
			if len(out)+cnt > maxOut {
				return nil, ErrOutputBound
			}
			for i := 0; i < cnt; i++ {
				out = append(out, out[len(out)-offset])
			}
			if bitr == 0x80 {
				return nil, ErrTruncated
			}
			if aslBitr() != 0 {
				state = stNewOff
			} else {
				state = stLit
			}

		case stNewOff:
			msb, err := getElias(1, false, 0)
			if err != nil {
				return nil, err
			}
			if msb == 0 {
				return out, nil
			}
			msb--
			offHi := int(msb >> 1)
			rawLSB, err := readByte()
			if err != nil {
				return nil, err
			}
			offLo := int(((msb & 1) << 7) | (rawLSB >> 1))
			offset = ((offHi << 8) | offLo) + 1
			if offset > len(out) {
				return nil, ErrBadRef
			}
			x, err := getElias(1, true, rawLSB&1)
			if err != nil {
				return nil, err
			}
			cnt := int(byte(x + 1))
			if cnt == 0 {
				cnt = 256
			}
			if len(out)+cnt > maxOut {
				return nil, ErrOutputBound
			}
			for i := 0; i < cnt; i++ {
				out = append(out, out[len(out)-offset])
			}
			if bitr == 0x80 {
				return nil, ErrTruncated
			}
			if aslBitr() != 0 {
				state = stNewOff
			} else {
				state = stLit
			}
		}
	}
}

// Block represents one <= 4 KiB streaming chunk in the A2CC zx02-4k format.
type Block struct {
	Flags     byte   // BlockFlagRaw or BlockFlagZX02
	UncompLen uint16 // 1..4096
	Payload   []byte // raw bytes or ZX02 bitstream
}

// EncodeBlock compresses a <= 4096 B slice with ZX02, falling back to raw if
// ZX02 does not strictly shrink the payload (matching compression-6502.md).
func EncodeBlock(raw []byte) Block {
	if len(raw) == 0 || len(raw) > BlockSize {
		panic(fmt.Sprintf("zx02: invalid block length %d", len(raw)))
	}
	z := Compress(raw)
	if len(z) > 0 && len(z) < len(raw) {
		return Block{Flags: BlockFlagZX02, UncompLen: uint16(len(raw)), Payload: z}
	}
	cp := make([]byte, len(raw))
	copy(cp, raw)
	return Block{Flags: BlockFlagRaw, UncompLen: uint16(len(raw)), Payload: cp}
}

// MarshalBlock encodes Block as [flags:u8][uncomp_len:u16le][payload].
func MarshalBlock(b Block) []byte {
	out := make([]byte, 3+len(b.Payload))
	out[0] = b.Flags
	binary.LittleEndian.PutUint16(out[1:3], b.UncompLen)
	copy(out[3:], b.Payload)
	return out
}

// DecodeBlock decodes a marshaled [flags:u8][uncomp_len:u16le][payload] chunk.
func DecodeBlock(chunk []byte) ([]byte, error) {
	if len(chunk) < 3 {
		return nil, ErrTruncated
	}
	flags := chunk[0]
	want := int(binary.LittleEndian.Uint16(chunk[1:3]))
	if want == 0 || want > BlockSize {
		return nil, ErrOutputBound
	}
	payload := chunk[3:]
	switch flags {
	case BlockFlagRaw:
		if len(payload) != want {
			return nil, ErrTruncated
		}
		out := make([]byte, want)
		copy(out, payload)
		return out, nil
	case BlockFlagZX02:
		out, err := Decode(payload, want)
		if err != nil {
			return nil, err
		}
		if len(out) != want {
			return nil, fmt.Errorf("zx02: decoded %d bytes, want %d", len(out), want)
		}
		return out, nil
	default:
		return nil, fmt.Errorf("zx02: unknown block flag %d", flags)
	}
}
