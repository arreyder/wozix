package gdbrsp

import (
	"bufio"
	"encoding/hex"
	"errors"
	"fmt"
	"net"
	"strings"
	"testing"
	"time"
)

const targetXML = `l<?xml version="1.0"?><target version="1.0"><architecture>m6502</architecture>
<feature name="mame.m6502"><reg name="a" bitsize="8" type="int"/><reg name="x" bitsize="8" type="int"/>
<reg name="y" bitsize="8" type="int"/><reg name="p" bitsize="8" type="int"/>
<reg name="sp" bitsize="16" type="data_ptr"/><reg name="pc" bitsize="16" type="code_ptr"/></feature></target>`

// fakeStub mimics MAME 0.285's gdbstub as observed: E01 on register reads
// before target.xml is fetched, T05 stop replies with sp/pc, ^C halts.
func fakeStub(t *testing.T) string {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { ln.Close() })
	go func() {
		conn, err := ln.Accept()
		if err != nil {
			return
		}
		defer conn.Close()
		r := bufio.NewReader(conn)
		mem := make([]byte, 0x10000)
		regs := []byte{0x00, 0x80, 0x00, 0x36, 0xFD, 0x01, 0x62, 0xFA}
		described := false
		bps := map[uint16]bool{}
		send := func(s string) { conn.Write([]byte("+")); conn.Write(frame(s)) }
		pc := func() uint16 { return uint16(regs[6]) | uint16(regs[7])<<8 }
		setPC := func(v uint16) { regs[6], regs[7] = byte(v), byte(v>>8) }
		stop := func() string { return fmt.Sprintf("T0504:%02x%02x;05:%02x%02x;", regs[4], regs[5], regs[6], regs[7]) }
		for {
			b, err := r.ReadByte()
			if err != nil {
				return
			}
			if b != '$' {
				continue
			}
			body, _ := r.ReadString('#')
			r.Discard(2)
			body = body[:len(body)-1]
			switch {
			case body == "qSupported":
				send("PacketSize=4000;qXfer:features:read+")
			case strings.HasPrefix(body, "qXfer:features:read:target.xml"):
				described = true
				send(targetXML)
			case body == "g":
				if !described {
					send("E01")
				} else {
					send(hex.EncodeToString(regs))
				}
			case strings.HasPrefix(body, "P"):
				var i int
				var v string
				fmt.Sscanf(body, "P%x=%s", &i, &v)
				d, _ := hex.DecodeString(v)
				off := []int{0, 1, 2, 3, 4, 6}[i]
				copy(regs[off:], d)
				send("OK")
			case strings.HasPrefix(body, "m"):
				var a, n int
				fmt.Sscanf(body, "m%x,%x", &a, &n)
				send(hex.EncodeToString(mem[a : a+n]))
			case strings.HasPrefix(body, "M"):
				var a, n int
				var d string
				fmt.Sscanf(strings.Replace(body, ":", " ", 1), "M%x,%x %s", &a, &n, &d)
				x, _ := hex.DecodeString(d)
				copy(mem[a:], x)
				send("OK")
			case strings.HasPrefix(body, "Z0,"):
				var a int
				fmt.Sscanf(body, "Z0,%x", &a)
				bps[uint16(a)] = true
				send("OK")
			case body == "s":
				setPC(pc() + 1)
				send(stop())
			case body == "c":
				conn.Write([]byte("+"))
				if bps[0x2000] {
					setPC(0x2000)
					conn.Write(frame(stop()))
					continue
				}
				// run until ^C
				for {
					c, err := r.ReadByte()
					if err != nil {
						return
					}
					if c == 0x03 {
						break
					}
				}
				setPC(0x20AF)
				conn.Write(frame(stop()))
			case body == "D":
				send("OK")
				return
			default:
				send("")
			}
		}
	}()
	return ln.Addr().String()
}

func TestClient(t *testing.T) {
	c, err := Dial(fakeStub(t), 2*time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer c.Close()
	if len(c.Regs()) != 6 {
		t.Fatalf("regs %+v", c.Regs())
	}
	r, err := c.ReadRegs()
	if err != nil || r["pc"] != 0xFA62 || r["sp"] != 0x01FD || r["p"] != 0x36 || r["x"] != 0x80 {
		t.Fatalf("regs %v %v", r, err)
	}
	if err := c.WriteReg("a", 0x42); err != nil {
		t.Fatal(err)
	}
	if err := c.WriteReg("pc", 0x1234); err != nil {
		t.Fatal(err)
	}
	if r, _ = c.ReadRegs(); r["a"] != 0x42 || r["pc"] != 0x1234 {
		t.Fatalf("after write %v", r)
	}
	if err := c.WriteMem(0x0300, []byte{0xAB, 0xCD}); err != nil {
		t.Fatal(err)
	}
	if b, err := c.ReadMem(0x0300, 2); err != nil || b[0] != 0xAB || b[1] != 0xCD {
		t.Fatalf("mem %x %v", b, err)
	}
	st, err := c.Step()
	if err != nil || st.PC != 0x1235 || st.SP != 0x01FD {
		t.Fatalf("step %+v %v", st, err)
	}
	// no breakpoint: Continue must halt with ^C and report a timeout
	st, err = c.Continue(200 * time.Millisecond)
	if !errors.Is(err, ErrTimeout) || st.PC != 0x20AF {
		t.Fatalf("continue/halt %+v %v", st, err)
	}
	if err := c.SetBreak(0x2000); err != nil {
		t.Fatal(err)
	}
	if st, err = c.Continue(2 * time.Second); err != nil || st.PC != 0x2000 || st.Signal != 5 {
		t.Fatalf("breakpoint %+v %v", st, err)
	}
}

func TestParseStop(t *testing.T) {
	st, err := ParseStop("T05watch:37c;")
	if err != nil || st.WatchKind != "watch" || st.WatchAddr != 0x037C {
		t.Fatalf("%+v %v", st, err)
	}
	if _, err := ParseStop("OK"); err == nil {
		t.Fatal("OK parsed as stop")
	}
}
