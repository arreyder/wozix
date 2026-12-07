// Package ccsvc implements the Linux-hosted remote cross-compilation service
// and the transport-independent A2CC v1 binary wire protocol (see
// docs/remote-compile-protocol.md).
package ccsvc

import (
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"hash/crc32"
	"io"
	"sort"
	"strconv"
	"strings"

	"apple2-lab/internal/zx02"
)

const (
	ProtoMagic   = "A2CC"
	ProtoVersion = 1

	RecReqMeta     byte = 0x01
	RecReqFile     byte = 0x02
	RecReqEnd      byte = 0x03
	RecRespStatus  byte = 0x10
	RecRespDiag    byte = 0x11
	RecRespBin     byte = 0x12
	RecRespMap     byte = 0x13
	RecRespAsm     byte = 0x14
	RecRespEnd     byte = 0x1F

	CompressNone   byte = 0
	CompressZX024K byte = 1

	// Hard protocol and resource bounds.
	MaxRequestBytes = 256 * 1024
	MaxFiles        = 32
	MaxFileBytes    = 64 * 1024
	MaxMetaBytes    = 8 * 1024
	MaxDiagBytes    = 16 * 1024
	MaxMapBytes     = 16 * 1024
	MaxAsmBytes     = 32 * 1024
	MaxBinBytes     = 46592 // $B600: maux flat BIN limit below $BE00
)

// SourceFile is one uploaded source/header file in a build request.
type SourceFile struct {
	Name    string `json:"name"`
	Content []byte `json:"-"`
	SHA256  string `json:"sha256,omitempty"`
	Size    int    `json:"size,omitempty"`
}

// Request is a structured A2CC v1 compilation request.
type Request struct {
	Compiler  string
	Opt       string
	CPU       string
	ABI       string
	SDK       string
	Out       string
	Compress  string // "zx02" (default) or "none"
	NoStdio   bool
	Std       string
	Warnings  []string
	Defines   []string
	WantAsm   bool
	WantMap   bool
	SharedDir string
	RawFlags  []string // unparsed/unknown keys captured for strict rejection
	Files     []SourceFile
}

// Response is a structured A2CC v1 compilation response.
type Response struct {
	ExitCode     byte
	CacheHit     bool
	CompressUsed byte
	RawSize      uint32
	CRC32        uint32
	SHA256       [32]byte
	BuildID      string
	Meta         map[string]string
	Diagnostics  string
	Binary       []byte // uncompressed native maux BIN
	WireBytes    int    // wire bytes of RESP_BIN_CHUNK payloads
	MapText      string
	AsmText      string
}

func writeHeader(w io.Writer) error {
	var hdr [8]byte
	copy(hdr[0:4], ProtoMagic)
	hdr[4] = ProtoVersion
	_, err := w.Write(hdr[:])
	return err
}

func readHeader(r io.Reader) error {
	var hdr [8]byte
	if _, err := io.ReadFull(r, hdr[:]); err != nil {
		return fmt.Errorf("a2cc: read header: %w", err)
	}
	if string(hdr[0:4]) != ProtoMagic {
		return fmt.Errorf("a2cc: bad magic %q", hdr[0:4])
	}
	if hdr[4] != ProtoVersion {
		return fmt.Errorf("a2cc: unsupported protocol version %d", hdr[4])
	}
	return nil
}

func writeRecord(w io.Writer, typ byte, payload []byte) error {
	var rh [5]byte
	rh[0] = typ
	binary.LittleEndian.PutUint32(rh[1:5], uint32(len(payload)))
	if _, err := w.Write(rh[:]); err != nil {
		return err
	}
	if len(payload) > 0 {
		_, err := w.Write(payload)
		return err
	}
	return nil
}

func readRecord(r io.Reader, maxLen uint32) (byte, []byte, error) {
	var rh [5]byte
	if _, err := io.ReadFull(r, rh[:]); err != nil {
		return 0, nil, err
	}
	typ := rh[0]
	n := binary.LittleEndian.Uint32(rh[1:5])
	if n > maxLen {
		return 0, nil, fmt.Errorf("a2cc: record 0x%02x length %d exceeds limit %d", typ, n, maxLen)
	}
	if n == 0 {
		return typ, nil, nil
	}
	buf := make([]byte, n)
	if _, err := io.ReadFull(r, buf); err != nil {
		return 0, nil, err
	}
	return typ, buf, nil
}

// WriteRequest serializes req onto w in A2CC v1 wire format.
func WriteRequest(w io.Writer, req *Request) error {
	if err := writeHeader(w); err != nil {
		return err
	}
	var mb bytes.Buffer
	addKV := func(k, v string) {
		if v != "" {
			fmt.Fprintf(&mb, "%s=%s\n", k, v)
		}
	}
	addKV("compiler", req.Compiler)
	addKV("opt", req.Opt)
	addKV("cpu", req.CPU)
	addKV("abi", req.ABI)
	addKV("sdk", req.SDK)
	addKV("out", req.Out)
	addKV("compress", req.Compress)
	if req.NoStdio {
		addKV("nostdio", "1")
	}
	addKV("std", req.Std)
	for _, wn := range req.Warnings {
		addKV("warn", wn)
	}
	for _, d := range req.Defines {
		addKV("define", d)
	}
	if req.WantAsm {
		addKV("want_asm", "1")
	}
	if req.WantMap {
		addKV("want_map", "1")
	}
	addKV("shared_dir", req.SharedDir)
	for _, rf := range req.RawFlags {
		addKV("flag", rf)
	}
	if err := writeRecord(w, RecReqMeta, mb.Bytes()); err != nil {
		return err
	}
	for _, f := range req.Files {
		if len(f.Name) > 65535 {
			return errors.New("a2cc: filename too long")
		}
		buf := make([]byte, 2+len(f.Name)+len(f.Content))
		binary.LittleEndian.PutUint16(buf[0:2], uint16(len(f.Name)))
		copy(buf[2:], f.Name)
		copy(buf[2+len(f.Name):], f.Content)
		if err := writeRecord(w, RecReqFile, buf); err != nil {
			return err
		}
	}
	return writeRecord(w, RecReqEnd, nil)
}

// ReadRequest parses a bounded A2CC v1 request from r.
func ReadRequest(r io.Reader) (*Request, error) {
	lr := io.LimitReader(r, MaxRequestBytes+1)
	req, err := readRequestMeta(lr)
	if err != nil {
		return nil, err
	}
	if err := readRequestBody(lr, req, MaxRequestBytes); err != nil {
		return nil, err
	}
	return req, nil
}

// readRequestMeta consumes only the stream header and the REQ_META record,
// leaving file payloads unread. Servers use it to validate metadata and admit
// queue capacity before buffering any source bytes.
func readRequestMeta(lr io.Reader) (*Request, error) {
	if err := readHeader(lr); err != nil {
		return nil, err
	}
	typ, payload, err := readRecord(lr, MaxFileBytes+256)
	if err != nil {
		return nil, fmt.Errorf("a2cc: read request record: %w", err)
	}
	if typ != RecReqMeta {
		return nil, fmt.Errorf("a2cc: expected REQ_META, got record 0x%02x", typ)
	}
	if len(payload) > MaxMetaBytes {
		return nil, errors.New("a2cc: REQ_META too large")
	}
	req := &Request{}
	for _, line := range strings.Split(string(payload), "\n") {
		line = strings.TrimRight(line, "\r")
		if line == "" {
			continue
		}
		k, v, ok := strings.Cut(line, "=")
		if !ok {
			return nil, fmt.Errorf("a2cc: malformed meta entry %q", line)
		}
		switch k {
		case "compiler":
			req.Compiler = v
		case "opt":
			req.Opt = v
		case "cpu":
			req.CPU = v
		case "abi":
			req.ABI = v
		case "sdk":
			req.SDK = v
		case "out":
			req.Out = v
		case "compress":
			req.Compress = v
		case "nostdio":
			req.NoStdio = v == "1" || v == "true"
		case "std":
			req.Std = v
		case "warn":
			req.Warnings = append(req.Warnings, v)
		case "define":
			req.Defines = append(req.Defines, v)
		case "want_asm":
			req.WantAsm = v == "1" || v == "true"
		case "want_map":
			req.WantMap = v == "1" || v == "true"
		case "shared_dir":
			req.SharedDir = v
		default:
			req.RawFlags = append(req.RawFlags, k+"="+v)
		}
	}
	return req, nil
}

// readRequestBody consumes REQ_FILE records plus the terminating REQ_END into
// a request whose meta was already decoded by readRequestMeta. File payload
// bytes are counted incrementally and decoding aborts with a protocol error
// as soon as the running total exceeds maxTotalBytes, so an oversized request
// is rejected before its full payload is buffered.
func readRequestBody(lr io.Reader, req *Request, maxTotalBytes int) error {
	var total int
	for {
		typ, payload, err := readRecord(lr, MaxFileBytes+256)
		if err != nil {
			return fmt.Errorf("a2cc: read request record: %w", err)
		}
		switch typ {
		case RecReqFile:
			if len(req.Files) >= MaxFiles {
				return fmt.Errorf("a2cc: too many files (max %d)", MaxFiles)
			}
			if len(payload) < 2 {
				return errors.New("a2cc: truncated REQ_FILE")
			}
			nlen := int(binary.LittleEndian.Uint16(payload[0:2]))
			if 2+nlen > len(payload) {
				return errors.New("a2cc: invalid REQ_FILE name length")
			}
			content := payload[2+nlen:]
			if len(content) > MaxFileBytes {
				return fmt.Errorf("a2cc: file exceeds %d B limit", MaxFileBytes)
			}
			total += len(payload)
			if total > maxTotalBytes {
				return fmt.Errorf("a2cc: request payload exceeds %d B total limit", maxTotalBytes)
			}
			req.Files = append(req.Files, SourceFile{
				Name:    string(payload[2 : 2+nlen]),
				Content: content,
			})

		case RecReqEnd:
			return nil

		default:
			return fmt.Errorf("a2cc: unknown request record 0x%02x", typ)
		}
	}
}

// WriteResponse serializes resp onto w in A2CC v1 wire format. If resp.Binary
// is non-empty and sendBin is true, it streams either raw or zx02-4k chunks.
func WriteResponse(w io.Writer, resp *Response, sendBin bool) error {
	if err := writeHeader(w); err != nil {
		return err
	}

	// Pre-encode binary chunks so we can report accurate wire_bytes in status.
	var binChunks [][]byte
	wireBytes := 0
	if sendBin && len(resp.Binary) > 0 {
		for off := 0; off < len(resp.Binary); off += zx02.BlockSize {
			end := min(off+zx02.BlockSize, len(resp.Binary))
			rawChunk := resp.Binary[off:end]
			if resp.CompressUsed == CompressZX024K {
				blk := zx02.EncodeBlock(rawChunk)
				m := zx02.MarshalBlock(blk)
				binChunks = append(binChunks, m)
				wireBytes += len(m)
			} else {
				binChunks = append(binChunks, rawChunk)
				wireBytes += len(rawChunk)
			}
		}
	}
	resp.WireBytes = wireBytes

	// Build RESP_STATUS payload.
	var st bytes.Buffer
	var fixed [44]byte
	fixed[0] = resp.ExitCode
	if resp.CacheHit {
		fixed[1] = 1
	}
	fixed[2] = resp.CompressUsed
	fixed[3] = 0
	binary.LittleEndian.PutUint32(fixed[4:8], resp.RawSize)
	binary.LittleEndian.PutUint32(fixed[8:12], resp.CRC32)
	copy(fixed[12:44], resp.SHA256[:])
	st.Write(fixed[:])
	bid := resp.BuildID
	if len(bid) > 64 {
		bid = bid[:64]
	}
	st.WriteByte(byte(len(bid)))
	st.WriteString(bid)

	// Deterministic sorted meta_kv.
	meta := make(map[string]string, len(resp.Meta)+1)
	for k, v := range resp.Meta {
		meta[k] = v
	}
	meta["wire_bytes"] = strconv.Itoa(wireBytes)
	keys := make([]string, 0, len(meta))
	for k := range meta {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	for _, k := range keys {
		fmt.Fprintf(&st, "%s=%s\n", k, meta[k])
	}
	if err := writeRecord(w, RecRespStatus, st.Bytes()); err != nil {
		return err
	}

	if resp.Diagnostics != "" {
		diag := []byte(resp.Diagnostics)
		if len(diag) > MaxDiagBytes {
			diag = append(diag[:MaxDiagBytes-20], []byte("\n...[truncated]\n")...)
		}
		if err := writeRecord(w, RecRespDiag, diag); err != nil {
			return err
		}
	}
	for _, ch := range binChunks {
		if err := writeRecord(w, RecRespBin, ch); err != nil {
			return err
		}
	}
	if resp.MapText != "" {
		mp := []byte(resp.MapText)
		if len(mp) > MaxMapBytes {
			mp = mp[:MaxMapBytes]
		}
		if err := writeRecord(w, RecRespMap, mp); err != nil {
			return err
		}
	}
	if resp.AsmText != "" {
		as := []byte(resp.AsmText)
		if len(as) > MaxAsmBytes {
			as = as[:MaxAsmBytes]
		}
		if err := writeRecord(w, RecRespAsm, as); err != nil {
			return err
		}
	}
	return writeRecord(w, RecRespEnd, nil)
}

// ReadResponse reads and verifies an A2CC v1 response from r.
func ReadResponse(r io.Reader) (*Response, error) {
	if err := readHeader(r); err != nil {
		return nil, err
	}
	resp := &Response{Meta: make(map[string]string)}
	seenStatus := false
	var binBuf bytes.Buffer
	for {
		typ, payload, err := readRecord(r, MaxBinBytes+1024)
		if err != nil {
			return nil, fmt.Errorf("a2cc: read response record: %w", err)
		}
		switch typ {
		case RecRespStatus:
			if len(payload) < 45 {
				return nil, errors.New("a2cc: truncated RESP_STATUS")
			}
			seenStatus = true
			resp.ExitCode = payload[0]
			resp.CacheHit = payload[1] != 0
			resp.CompressUsed = payload[2]
			resp.RawSize = binary.LittleEndian.Uint32(payload[4:8])
			resp.CRC32 = binary.LittleEndian.Uint32(payload[8:12])
			copy(resp.SHA256[:], payload[12:44])
			bidLen := int(payload[44])
			if 45+bidLen > len(payload) {
				return nil, errors.New("a2cc: invalid build_id length")
			}
			resp.BuildID = string(payload[45 : 45+bidLen])
			for _, line := range strings.Split(string(payload[45+bidLen:]), "\n") {
				if line == "" {
					continue
				}
				if k, v, ok := strings.Cut(line, "="); ok {
					resp.Meta[k] = v
				}
			}

		case RecRespDiag:
			resp.Diagnostics += string(payload)

		case RecRespBin:
			if !seenStatus {
				return nil, errors.New("a2cc: RESP_BIN before RESP_STATUS")
			}
			resp.WireBytes += len(payload)
			if resp.CompressUsed == CompressZX024K {
				dec, err := zx02.DecodeBlock(payload)
				if err != nil {
					return nil, fmt.Errorf("a2cc: zx02 block decode: %w", err)
				}
				binBuf.Write(dec)
			} else {
				binBuf.Write(payload)
			}
			if binBuf.Len() > MaxBinBytes {
				return nil, errors.New("a2cc: binary exceeds MaxBinBytes")
			}

		case RecRespMap:
			resp.MapText += string(payload)

		case RecRespAsm:
			resp.AsmText += string(payload)

		case RecRespEnd:
			if !seenStatus {
				return nil, errors.New("a2cc: missing RESP_STATUS")
			}
			resp.Binary = binBuf.Bytes()
			if len(resp.Binary) > 0 {
				if uint32(len(resp.Binary)) != resp.RawSize {
					return nil, fmt.Errorf("a2cc: size mismatch: got %d, want %d", len(resp.Binary), resp.RawSize)
				}
				gotCRC := crc32.ChecksumIEEE(resp.Binary)
				if gotCRC != resp.CRC32 {
					return nil, fmt.Errorf("a2cc: crc32 mismatch: got %08x, want %08x", gotCRC, resp.CRC32)
				}
				gotSHA := sha256.Sum256(resp.Binary)
				if gotSHA != resp.SHA256 {
					return nil, fmt.Errorf("a2cc: sha256 mismatch: got %s, want %s",
						hex.EncodeToString(gotSHA[:]), hex.EncodeToString(resp.SHA256[:]))
				}
			}
			return resp, nil

		default:
			return nil, fmt.Errorf("a2cc: unknown response record 0x%02x", typ)
		}
	}
}
