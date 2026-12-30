// Command a2mon talks to the A2MON management monitor.
//
// Transport (one of):
//
//	-port /dev/ttyUSB0 [-baud 9600]   physical IIe via the Super Serial Card
//	-listen 127.0.0.1:6502            accept MAME's bitbanger (-bitb socket.127.0.0.1:6502)
//	-dial host:port                   any TCP endpoint speaking the raw stream
//
// Commands:
//
//	hello | status | peek ADDR LEN [-io] | poke ADDR HEX [-io] | call ADDR [-a N -x N -y N]
//	echo HEX | exit | selftest [-o FILE]   echo, diskless return and smoke test
//	top on|off|stats|screen | bench ADDR | load ADDR FILE | soak [ADDR]
//	vbl | faultcheck [timeout]          idle VBL sample and framing recovery
//	iptest | tun IFACE                  native IPv4 qualification and TUN relay
package main

import (
	"bytes"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"net"
	"os"
	"strconv"
	"strings"
	"time"

	"go.bug.st/serial"

	"apple2-lab/internal/a2mon"
	"apple2-lab/internal/applesoft"
	"apple2-lab/internal/serialtrace"
)

var transcript *serialtrace.Trace

func main() {
	fs := flag.NewFlagSet("a2mon", flag.ExitOnError)
	port := fs.String("port", "", "serial device")
	baud := fs.Int("baud", 9600, "initial baud rate")
	fast := fs.Bool("19200", false, "negotiate 19200 with the optional monitor, return at 9600")
	faster := fs.Bool("115200", false, "negotiate 115200 with the high-speed monitor, return at 9600")
	hsEngine := fs.Bool("hs-engine", false, "use the optional high-speed frame engine at 19200")
	listen := fs.String("listen", "", "accept one TCP connection (MAME bitbanger)")
	dial := fs.String("dial", "", "connect to TCP host:port")
	wait := fs.Duration("wait", 2*time.Minute, "how long to wait for the connection / first HELLO")
	allowIO := fs.Bool("io", false, "allow $C000-$CFFF")
	a := fs.Int("a", 0, "A register (call)")
	x := fs.Int("x", 0, "X register (call)")
	y := fs.Int("y", 0, "Y register (call)")
	out := fs.String("o", "", "JSON report (selftest)")
	capture := fs.String("pcap", "", "native IPv4: write packets to a new raw-IP pcap file")
	duration := fs.Duration("duration", 0, "TUN bridge duration (zero waits for a signal)")
	activeTCP := fs.Uint("tcp-connect", 0, "TUN: ask the Apple to open TCP to this port on the isolated peer")
	tunMTU := fs.Int("mtu", a2mon.IPv4MTU, "TUN datagram MTU (TCP variant supports up to 576)")
	pace := fs.Duration("pace", 0, "optional delay between raw request bytes")
	count := fs.Int("count", 1, "exchange repetitions")
	bulk := fs.Int("bulk", 0, "bench: substitute a bulk write/read of this many bytes")
	vary := fs.Bool("vary", false, "soak: rotate through short and full-sized echo requests")
	retries := fs.Int("retries", 4, "retries per request after HELLO")
	boot := fs.String("boot", "", "physical: verify and CALL an installed diskless image before using the binary protocol")
	entry := fs.Uint("entry", 0x7000, "Applesoft address for -boot")
	basicPace := fs.Duration("basic-pace", 2*time.Millisecond, "Applesoft pacing for -boot")
	returnBasic := fs.Bool("return", false, "return to Applesoft after this command")
	topEnabled := fs.Bool("top", false, "enable the dashboard during bench")
	backup := fs.String("backup", "", "load: save original target RAM to a new file")
	verbose := fs.Bool("v", false, "log retries")
	resident := fs.Bool("resident", false, "selftest: also check live access while the BASIC demo (apps/a2mon/startup.bas) runs")
	if len(os.Args) < 2 {
		fs.Usage()
		os.Exit(2)
	}
	fs.Parse(os.Args[1:])
	if *fast && *faster {
		fatal(errors.New("choose one negotiated rate"))
	}
	fastRate := 19200
	if *faster {
		fastRate, *fast, *hsEngine = 115200, true, true
	}
	args := fs.Args()
	if len(args) == 0 {
		fatal(errors.New("command required: hello|status|peek|poke|call|echo|exit|selftest|top|bench|load|soak|vbl|faultcheck|baudtest|iptest|tun|stream-test|stream-window"))
	}

	if *bulk < 0 || *bulk > 8192 || (*bulk > 0 && args[0] != "bench") || *pace < 0 || *count < 1 || *retries < 0 || *basicPace < 0 || (*boot != "" && (*port == "" || *entry < 0x200 || *entry > 0xbfe0)) {
		fatal(errors.New("invalid pacing, count or retry limit"))
	}
	var baudFault string
	if args[0] == "baudtest" {
		if len(args) > 1 {
			baudFault = args[1]
		}
		if baudFault != "" && baudFault != "abandon" && baudFault != "bad-token" && baudFault != "disconnect" {
			fatal(errors.New("baudtest expects abandon, bad-token or disconnect"))
		}
	}
	if *fast && (*port == "" || *baud != 9600 || *boot == "" || args[0] == "exit") {
		fatal(errors.New("baud negotiation needs a physical port and an installed monitor booted from 9600 Applesoft"))
	}
	if *hsEngine && !*fast {
		fatal(errors.New("-hs-engine requires -19200"))
	}
	if args[0] == "baudtest" && !*fast {
		fatal(errors.New("baudtest needs -19200"))
	}
	var err error
	if *port != "" {
		transcript, err = serialtrace.OpenEnv()
		check(err)
		defer closeTrace()
	}
	rw, err := open(*port, *baud, *listen, *dial, *wait)
	check(err)
	defer rw.Close()
	entryStart := time.Now()
	if *boot != "" {
		image, err := os.ReadFile(*boot)
		check(err)
		if len(image) < applesoft.EntryBytes {
			fatal(errors.New("boot image is too short"))
		}
		basic := applesoft.New(transcript.Wrap(rw, "basic"), *basicPace)
		basic.Trace = transcript
		check(basic.Verify(uint16(*entry), image[:applesoft.EntryBytes]))
		check(basic.Enter(uint16(*entry)))
		time.Sleep(50 * time.Millisecond)
	}
	var wire io.ReadWriter = rw
	if args[0] != "roms" {
		wire = transcript.Wrap(rw, "a2mon")
	}
	if *pace > 0 {
		wire = pacedLink{ReadWriter: wire, pace: *pace}
	}
	c := a2mon.NewObservedClient(wire, transcript)
	if *verbose {
		c.Log = func(f string, a ...any) { fmt.Fprintf(os.Stderr, f+"\n", a...) }
	}
	// First contact: the machine may still be booting; retry HELLO.
	var h *a2mon.Hello
	deadline := time.Now().Add(*wait)
	for {
		c.Retries = 0
		h, err = c.Hello()
		if err == nil || time.Now().After(deadline) {
			break
		}
	}
	check(err)
	if *boot != "" {
		transcript.Emit(serialtrace.Event{Kind: "session", Mode: "basic", Operation: "Monitor entry", Result: "ok", Duration: time.Since(entryStart)})
	}
	c.Retries = *retries
	exit := c.Exit
	if *port != "" {
		exit = c.ExitToApplesoft
	}

	wireBaud := *baud
	if *fast {
		if !h.BaudSwitch || (*hsEngine && !h.HighSpeed) {
			fatal(errors.New("monitor does not advertise baud negotiation"))
		}
		port := rw.(serialMode)
		if *topEnabled {
			_, err := c.Dashboard(a2mon.TopOn)
			check(err)
		}
		confirmed, err := negotiate(c, port, baudFault, fastRate, *hsEngine)
		check(err)
		if !confirmed {
			return
		}
		wireBaud = fastRate
		*returnBasic = true
		exit = func() error {
			err := c.ExitAndRestore(func() error { return changeBaud(port, 9600) })
			if err != nil {
				return errors.Join(err, passiveRecovery(c, port))
			}
			return nil
		}
	}
	completed := func(err error) {
		if *returnBasic && h.Diskless {
			err = errors.Join(err, exit())
		}
		check(err)
	}
	switch args[0] {
	case "stream-window":
		completed(nativeTCPWindowBench(c))
	case "stream-test":
		err := nativeTCPStreamTest(c)
		if err == nil {
			fmt.Println("PASS native TCP streams, windows and bounded replay")
		}
		completed(err)
	case "tun":
		*returnBasic = true
		if !h.NativeIPv4 || len(args) != 2 || *duration < 0 || *activeTCP > 65535 || (*activeTCP != 0 && !h.NativeTCP) ||
			*tunMTU < a2mon.IPv4MTU || *tunMTU > a2mon.LargeIPv4MTU || (*tunMTU > a2mon.IPv4MTU && !h.LargeIPv4) {
			completed(errors.New("expected tun IFACE with the native IPv4 monitor"))
			return
		}
		result, err := bridgeTUN(c, args[1], *capture, *topEnabled, *duration, h.NativeTCP, uint16(*activeTCP), *tunMTU, wireBaud)
		completed(errors.Join(err, writeResult(*out, result)))
	case "iptest":
		if !h.NativeIPv4 {
			completed(errors.New("iptest requires the native IPv4 image"))
			return
		}
		result, err := runIPTest(c, wire, *topEnabled, wireBaud, *count, *capture)
		if err == nil {
			err = writeResult(*out, result)
		}
		completed(err)
	case "baudtest":
		if baudFault == "disconnect" {
			check(faultCheck(c, wire, true))
			return
		}
		state, err := c.Baud(a2mon.BaudQuery, [4]byte{})
		if err == nil {
			printJSON(state)
		}
		completed(err)
	case "top":
		need(args, 2)
		if !h.Dashboard {
			fatal(errors.New("TOP requires the A2TOP image"))
		}
		var command byte
		switch args[1] {
		case "on":
			command = a2mon.TopOn
		case "off":
			command = a2mon.TopOff
		case "stats":
			command = a2mon.TopSnapshot
		case "screen":
			screen, err := readTextPage(c)
			if err == nil {
				fmt.Print(screen)
			}
			completed(err)
			return
		default:
			fatal(errors.New("top expects on|off|stats|screen"))
		}
		result, err := c.Dashboard(command)
		if err == nil {
			printJSON(result)
		}
		completed(err)
	case "bench":
		need(args, 2)
		report, err := characterize(c, h, addr(args[1]), *count, *topEnabled, *bulk)
		if err == nil {
			err = writeResult(*out, map[string]any{"hello": h, "dashboard": *topEnabled, "baud": wireBaud, "measurements": report})
		}
		completed(err)
	case "roms":
		need(args, 3)
		if *topEnabled && h.Dashboard {
			_, err := c.Dashboard(a2mon.TopOn)
			check(err)
		}
		completed(captureROMs(c, h, args[1], args[2]))
	case "save":
		need(args, 4)
		n, err := strconv.Atoi(args[2])
		if err != nil {
			completed(err)
		}
		completed(saveMemory(c, addr(args[1]), n, args[3]))
	case "load":
		need(args, 3)
		completed(nativeLoad(c, h, addr(args[1]), args[2], *backup))
	case "soak":
		var scratch uint16
		if len(args) > 1 {
			scratch = addr(args[1])
		}
		err := echoSoak(c, h, *count, scratch, *vary)
		if *out != "" && h.Dashboard {
			stats, statErr := c.Dashboard(a2mon.TopSnapshot)
			err = errors.Join(err, statErr)
			if statErr == nil {
				err = errors.Join(err, writeResult(*out, stats))
				if stats.UART != 0 || stats.Overruns != 0 || stats.CRC != 0 || stats.Replays != 0 {
					err = errors.Join(err, fmt.Errorf("nonzero soak error counters: %+v", stats))
				}
			}
		}
		completed(err)
	case "vbl":
		completed(inspectVBL(c, *topEnabled))
	case "faultcheck":
		leavePartial := len(args) > 1 && args[1] == "timeout"
		if leavePartial && *returnBasic {
			fatal(errors.New("faultcheck timeout leaves the monitor to expire"))
		}
		completed(faultCheck(c, wire, leavePartial))
	case "hello":
		printJSON(map[string]any{"hello": h, "machine": h.Machine()})
		completed(nil)
	case "status":
		s, err := c.Status()
		if err == nil {
			printJSON(s)
		}
		completed(err)
	case "peek":
		need(args, 3)
		n, _ := strconv.Atoi(args[2])
		b, err := c.Peek(addr(args[1]), n, *allowIO)
		if err == nil {
			fmt.Print(hex.Dump(b))
		}
		completed(err)
	case "poke":
		need(args, 3)
		b, err := hex.DecodeString(args[2])
		check(err)
		completed(c.Poke(addr(args[1]), b, *allowIO))
	case "call":
		need(args, 2)
		r, err := c.Call(addr(args[1]), a2mon.Regs{A: byte(*a), X: byte(*x), Y: byte(*y)})
		if err == nil {
			printJSON(r)
		}
		completed(err)
	case "exit":
		if !h.Diskless {
			fatal(errors.New("EXIT requires the diskless monitor"))
		}
		check(exit())
	case "echo":
		need(args, 2)
		data, err := hex.DecodeString(args[1])
		check(err)
		if len(data) == 0 || len(data) > a2mon.MaxPeek {
			fatal(fmt.Errorf("echo payload must be 1-%d bytes", a2mon.MaxPeek))
		}
		start := time.Now()
		for i := 0; i < *count; i++ {
			reply, err := c.Do(a2mon.CmdEcho, data)
			if err != nil {
				completed(err)
			}
			if !bytes.Equal(reply, data) {
				completed(fmt.Errorf("echo %d: mismatched payload", i+1))
			}
		}
		elapsed := time.Since(start)
		fmt.Printf("%d byte-exact echoes, %d bytes per direction in %s (%.1f B/s/direction)\n",
			*count, len(data)*(*count), elapsed.Round(time.Millisecond), float64(len(data)*(*count))/elapsed.Seconds())
		completed(nil)
	case "selftest":
		var rep report
		if h.Diskless {
			rep = disklessSelftest(c, h, exit, wire)
		} else {
			rep = selftest(c, h, *resident)
		}
		if *out != "" {
			b, _ := json.MarshalIndent(rep, "", "  ")
			os.WriteFile(*out, b, 0o644)
		}
		for _, s := range rep.Steps {
			st := "PASS"
			if !s.Pass {
				st = "FAIL"
			}
			fmt.Printf("%s %-28s %s\n", st, s.Name, s.Detail)
		}
		if !rep.Pass {
			closeTrace()
			os.Exit(1)
		}
	default:
		fatal(fmt.Errorf("unknown command %q", args[0]))
	}
}

type step struct {
	Name   string `json:"name"`
	Pass   bool   `json:"pass"`
	Detail string `json:"detail,omitempty"`
	Millis int64  `json:"ms"`
}

type report struct {
	Hello   *a2mon.Hello `json:"hello"`
	Machine string       `json:"machine"`
	Steps   []step       `json:"steps"`
	Pass    bool         `json:"pass"`
}

// selftest exercises every command and both protection rules.
func selftest(c *a2mon.Client, h *a2mon.Hello, resident bool) report {
	rep := report{Hello: h, Machine: h.Machine(), Pass: true}
	run := func(name string, fn func() (string, error)) {
		t0 := time.Now()
		d, err := fn()
		s := step{Name: name, Pass: err == nil, Detail: d, Millis: time.Since(t0).Milliseconds()}
		if err != nil {
			s.Detail = err.Error()
		}
		rep.Pass = rep.Pass && s.Pass
		rep.Steps = append(rep.Steps, s)
	}
	run("hello machine id", func() (string, error) {
		if h.Proto != 1 {
			return "", fmt.Errorf("proto %d", h.Proto)
		}
		if h.Machine() != "Apple IIe (enhanced)" {
			return "", fmt.Errorf("machine id %v (%s)", h.MachineID, h.Machine())
		}
		if h.Resident != resident {
			return "", fmt.Errorf("resident flag %v, expected %v", h.Resident, resident)
		}
		return fmt.Sprintf("%s, monitor $%04X-$%04X, slot %d", h.Machine(), h.Load, h.End, h.Slot), nil
	})
	if !resident { // in IRQ context ProDOS has the language card RAM mapped
		run("peek monitor ROM $F800", func() (string, error) {
			b, err := c.Peek(0xF800, 4, false)
			// $F800: PLOT entry of the enhanced IIe monitor (LSR A; PHP; JSR GBASCALC)
			if err == nil && !bytes.Equal(b, []byte{0x4A, 0x08, 0x20, 0x47}) {
				err = fmt.Errorf("$F800 = % X, not the monitor ROM", b)
			}
			return fmt.Sprintf("% X", b), err
		})
	}
	pattern := make([]byte, 600)
	for i := range pattern {
		pattern[i] = byte(i*7 + 3)
	}
	run("poke+peek 600 bytes @ $4000", func() (string, error) {
		if err := c.Poke(0x4000, pattern, false); err != nil {
			return "", err
		}
		b, err := c.Peek(0x4000, len(pattern), false)
		if err == nil && !bytes.Equal(b, pattern) {
			err = errors.New("read-back mismatch")
		}
		return "", err
	})
	run("call LDA/LDX/INY/RTS @ $0380", func() (string, error) {
		// LDA #$42 ; LDX #$07 ; INY ; RTS -- page 3 is free under ProDOS
		// and BASIC, so the same step is safe in the resident build
		if err := c.Poke(0x0380, []byte{0xA9, 0x42, 0xA2, 0x07, 0xC8, 0x60}, false); err != nil {
			return "", err
		}
		r, err := c.Call(0x0380, a2mon.Regs{Y: 0x10})
		if err == nil && (r.A != 0x42 || r.X != 0x07 || r.Y != 0x11) {
			err = fmt.Errorf("registers %+v", r)
		}
		return fmt.Sprintf("%+v", r), err
	})
	run("refuse peek $C000 (no -io)", func() (string, error) {
		_, err := c.Peek(0xC000, 1, false)
		var se *a2mon.StatusError
		if errors.As(err, &se) && se.Status == a2mon.StIOProt {
			return "refused as expected", nil
		}
		return "", fmt.Errorf("expected I/O refusal, got %v", err)
	})
	run("refuse poke over monitor", func() (string, error) {
		err := c.Poke(h.Load+0x10, []byte{0xEA}, false)
		var se *a2mon.StatusError
		if errors.As(err, &se) && se.Status == a2mon.StSelf {
			return "refused as expected", nil
		}
		return "", fmt.Errorf("expected self-protection, got %v", err)
	})
	run("echo 240 bytes with $7E/$7D", func() (string, error) {
		e := bytes.Repeat([]byte{0x7E, 0x7D, 0x00, 0xFF}, 60)
		b, err := c.Echo(e)
		if err == nil && !bytes.Equal(b, e) {
			err = errors.New("echo mismatch")
		}
		return "", err
	})
	if resident {
		run("live: BASIC counter moves", func() (string, error) {
			a, err := c.Peek(0x0300, 1, false)
			if err != nil {
				return "", err
			}
			time.Sleep(300 * time.Millisecond)
			b, err := c.Peek(0x0300, 1, false)
			if err == nil && a[0] == b[0] {
				err = fmt.Errorf("counter at $0300 did not change (%02X)", a[0])
			}
			return fmt.Sprintf("$0300: %02X -> %02X", a[0], b[0]), err
		})
		run("call BRK (resident): FAULT reply, monitor intact", func() (string, error) {
			// a BRK inside CALLed code runs in the monitor's IRQ context:
			// the hook must unwind to the CALL, not park
			if err := c.Poke(0x0390, []byte{0xA9, 0x5A, 0xA2, 0xA5, 0x00, 0x00}, false); err != nil {
				return "", err
			}
			_, err := c.Call(0x0390, a2mon.Regs{Y: 0x33})
			var f *a2mon.Fault
			if !errors.As(err, &f) || f.A != 0x5A || f.X != 0xA5 || f.PC != 0x0396 {
				return "", fmt.Errorf("expected fault A=5A X=A5 PC=$0396, got %v", err)
			}
			if r, err := c.Fault(); err != nil || r.Parked || r.Count != 0 {
				return "", fmt.Errorf("a CALL fault must not park or count: %+v %v", r, err)
			}
			return f.Error(), nil
		})
		run("live: host flag ends BASIC loop", func() (string, error) {
			// STARTUP then CALLs $0310: a BRK there crashes BASIC itself
			if err := c.Poke(0x0310, []byte{0xA9, 0x5A, 0xA2, 0xA5, 0x00, 0x00}, false); err != nil {
				return "", err
			}
			if err := c.Poke(0x0301, []byte{1}, false); err != nil {
				return "", err
			}
			deadline := time.Now().Add(20 * time.Second)
			for time.Now().Before(deadline) {
				b, err := c.Peek(0x0302, 1, false)
				if err != nil {
					return "", err
				}
				if b[0] == 42 {
					return "BASIC wrote 42 to $0302", nil
				}
				time.Sleep(100 * time.Millisecond)
			}
			return "", errors.New("BASIC never saw the flag")
		})
		var rec *a2mon.FaultRecord
		run("fault: BRK in BASIC parks the machine", func() (string, error) {
			deadline := time.Now().Add(20 * time.Second)
			for time.Now().Before(deadline) {
				r, err := c.Fault()
				if err != nil {
					return "", err
				}
				if r.Parked {
					rec = r
					if r.PC != 0x0316 || r.A != 0x5A || r.X != 0xA5 || r.Count != 1 {
						return "", fmt.Errorf("fault record %+v (want PC=$0316 A=5A X=A5, 1 fault)", *r)
					}
					return fmt.Sprintf("PC=$%04X A=$%02X X=$%02X S=$%02X switches=%08b stack % X",
						r.PC, r.A, r.X, r.S, r.Switches, r.Stack), nil
				}
				time.Sleep(100 * time.Millisecond)
			}
			return "", errors.New("no parked fault within 20 s")
		})
		run("parked: monitor still answers", func() (string, error) {
			if rec == nil {
				return "", errors.New("not parked")
			}
			st, err := c.Status()
			if err != nil {
				return "", err
			}
			b, err := c.Peek(0x0310, 6, false)
			if err == nil && b[4] != 0x00 {
				err = fmt.Errorf("$0314 = %02X, not the BRK", b[4])
			}
			return fmt.Sprintf("frames ok %d; code at $0310: % X", st.FramesOK, b), err
		})
		run("resume: BASIC warm start, monitor survives", func() (string, error) {
			if rec == nil {
				return "", errors.New("not parked")
			}
			if err := c.Resume(a2mon.ResumeWarm, 0); err != nil {
				return "", err
			}
			time.Sleep(1500 * time.Millisecond)
			r, err := c.Fault()
			if err != nil {
				return "", fmt.Errorf("monitor gone after resume: %v", err)
			}
			if r.Parked || r.Count != 1 {
				return "", fmt.Errorf("after resume %+v", *r)
			}
			var se *a2mon.StatusError
			if err := c.Resume(a2mon.ResumeWarm, 0); !errors.As(err, &se) || se.Status != a2mon.StUnavail {
				return "", fmt.Errorf("a second resume must be refused, got %v", err)
			}
			return "not parked, 1 fault recorded; RESUME now refused", nil
		})
	}
	run("status counters", func() (string, error) {
		s, err := c.Status()
		if err == nil && s.FramesOK < 8 {
			err = fmt.Errorf("frames_ok %d", s.FramesOK)
		}
		if s != nil {
			return fmt.Sprintf("%+v", *s), err
		}
		return "", err
	})
	if !resident {
		run("fault: BRK in called code", func() (string, error) {
			// LDA #$5A ; LDX #$A5 ; BRK ; signature byte
			if err := c.Poke(0x0390, []byte{0xA9, 0x5A, 0xA2, 0xA5, 0x00, 0x00}, false); err != nil {
				return "", err
			}
			_, err := c.Call(0x0390, a2mon.Regs{Y: 0x33})
			var f *a2mon.Fault
			if !errors.As(err, &f) {
				return "", fmt.Errorf("expected a fault, got %v", err)
			}
			if f.A != 0x5A || f.X != 0xA5 || f.Y != 0x33 || f.PC != 0x0396 {
				return "", fmt.Errorf("fault record %+v (want A=5A X=A5 Y=33 PC=$0396)", *f)
			}
			return f.Error(), nil
		})
		run("call after a fault", func() (string, error) {
			r, err := c.Call(0x0380, a2mon.Regs{Y: 0x20})
			if err == nil && (r.A != 0x42 || r.Y != 0x21) {
				err = fmt.Errorf("registers %+v", r)
			}
			return fmt.Sprintf("%+v", r), err
		})
		run("mli GET_PREFIX", func() (string, error) {
			e, _, err := c.MLI(0xC7, []byte{1, 0x00, 0x0A}) // buffer $0A00
			if err != nil {
				return "", err
			}
			if e != 0 {
				return "", fmt.Errorf("MLI error $%02X", e)
			}
			b, err := c.Peek(0x0A00, 1, false)
			if err != nil {
				return "", err
			}
			n := int(b[0])
			if n == 0 || n > 64 {
				return "", fmt.Errorf("prefix length %d", n)
			}
			b, err = c.Peek(0x0A01, n, false)
			if err == nil && b[0] != '/' {
				err = fmt.Errorf("prefix %q", b)
			}
			return string(b), err
		})
		run("aux: RamWorks bank 5 write/read", func() (string, error) {
			pat := make([]byte, 300) // two AUX frames each way
			for i := range pat {
				pat[i] = byte(i*7 + 1)
			}
			if err := c.AuxWrite(5, 0x6000, pat); err != nil {
				return "", err
			}
			got, err := c.AuxRead(5, 0x6000, len(pat))
			if err != nil {
				return "", err
			}
			if !bytes.Equal(got, pat) {
				return "", errors.New("bank 5 read back differs from what was written")
			}
			other, err := c.AuxRead(6, 0x6000, 32)
			if err != nil {
				return "", err
			}
			if bytes.Equal(other, pat[:32]) {
				return "", errors.New("bank 6 shows bank 5's data: bank select not working")
			}
			main, err := c.Peek(0x6000, 32, false)
			if err != nil {
				return "", err
			}
			if bytes.Equal(main, pat[:32]) {
				return "", errors.New("aux write landed in main memory")
			}
			return "300 bytes round-trip in bank 5; bank 6 and main memory untouched", nil
		})
	} else {
		run("aux refused (resident)", func() (string, error) {
			_, err := c.AuxRead(5, 0x6000, 1)
			var se *a2mon.StatusError
			if errors.As(err, &se) && se.Status == a2mon.StUnavail {
				return "refused as expected", nil
			}
			return "", fmt.Errorf("expected 'not available', got %v", err)
		})
		run("mli refused (resident)", func() (string, error) {
			_, _, err := c.MLI(0xC7, []byte{1, 0x00, 0x0A})
			var se *a2mon.StatusError
			if errors.As(err, &se) && se.Status == a2mon.StUnavail {
				return "refused as expected", nil
			}
			return "", fmt.Errorf("expected 'not available', got %v", err)
		})
	}
	if !resident {
		// last: the monitor is gone after BOOT; the a2mon disk autostarts
		// A2MON.SYSTEM again, so a fresh HELLO proves the boot happened
		run("boot slot 7, monitor comes back", func() (string, error) {
			if err := c.Boot(7); err != nil {
				return "", err
			}
			c.Retries = 0
			deadline := time.Now().Add(60 * time.Second)
			for time.Now().Before(deadline) {
				h2, err := c.Hello()
				if err == nil {
					st, err := c.Status()
					if err != nil {
						return "", err
					}
					if st.FramesOK > 3 {
						return "", fmt.Errorf("frame counter %d: the monitor did not restart", st.FramesOK)
					}
					return fmt.Sprintf("back after reboot (%s, frames since boot %d)", h2.Machine(), st.FramesOK), nil
				}
			}
			return "", errors.New("no HELLO within 60 s of BOOT")
		})
	}
	return rep
}

type pacedLink struct {
	io.ReadWriter
	pace time.Duration
}

func (p pacedLink) Write(data []byte) (int, error) {
	for i := range data {
		if i != 0 {
			time.Sleep(p.pace)
		}
		n, err := p.ReadWriter.Write(data[i : i+1])
		if err != nil {
			return i, err
		}
		if n != 1 {
			return i, io.ErrShortWrite
		}
	}
	return len(data), nil
}

func open(port string, baud int, listen, dial string, wait time.Duration) (io.ReadWriteCloser, error) {
	switch {
	case port != "":
		p, err := serial.Open(port, &serial.Mode{BaudRate: baud, DataBits: 8, Parity: serial.NoParity, StopBits: serial.OneStopBit})
		if err != nil {
			return nil, err
		}
		p.SetReadTimeout(100 * time.Millisecond)
		return p, nil
	case listen != "":
		l, err := net.Listen("tcp", listen)
		if err != nil {
			return nil, err
		}
		defer l.Close()
		l.(*net.TCPListener).SetDeadline(time.Now().Add(wait))
		return l.Accept()
	case dial != "":
		return net.DialTimeout("tcp", dial, wait)
	}
	return nil, errors.New("one of -port, -listen, -dial is required")
}

func addr(s string) uint16 {
	n, err := strconv.ParseUint(strings.TrimPrefix(strings.TrimPrefix(s, "$"), "0x"), 16, 16)
	check(err)
	return uint16(n)
}

func need(a []string, n int) {
	if len(a) < n {
		fatal(fmt.Errorf("%s: missing arguments", a[0]))
	}
}

func printJSON(v any) {
	b, _ := json.MarshalIndent(v, "", "  ")
	fmt.Println(string(b))
}

func check(err error) {
	if err != nil {
		fatal(err)
	}
}

func closeTrace() {
	if err := transcript.Close(); err != nil {
		fmt.Fprintln(os.Stderr, "a2mon: recording:", err)
	}
}

func fatal(err error) {
	transcript.Emit(serialtrace.Event{Kind: "failure", Operation: "Monitor", Result: "error", Text: err.Error()})
	closeTrace()
	fmt.Fprintln(os.Stderr, "a2mon:", err)
	os.Exit(1)
}
