// Command a2hs drives the EXPERIMENTAL high-speed A2MON extension
// (firmware/a2mon/hs.inc, docs/research/ssc-115200.md). It is separate
// from a2mon so the qualified 9600/19200 tooling stays unchanged.
//
// Transport (one of):
//
//	-port DEV -boot IMAGE [-entry 9000]   physical: Applesoft CALL at 9600, then negotiate
//	-listen 127.0.0.1:P                   MAME bitbanger (A2_SSC_FOLLOW_BAUD retunes MAME)
//
// Rate: -rate 115200 (default) or 19200; -engine forces the byte-time
// engine at 19200; -rtsgate enables RTS-gated idle dashboard drawing.
//
// Commands:
//
//	selftest                negotiate, exercise, exit (MAME regression)
//	watchdog                negotiate, then go silent: the monitor must return to 9600 BASIC
//	abandon | bad-token     rollback trials (host stays/returns at 9600)
//	bench [-count N]        echo/write/read/stream throughput, JSON with -o
//	soak [-count N]         byte-exact echoes over all values and sizes
//	read ADDR LEN FILE      streamed read to a file
//	info                    engine counters
package main

import (
	"bytes"
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	mrand "math/rand"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	"go.bug.st/serial"

	"apple2-lab/internal/a2mon"
	"apple2-lab/internal/applesoft"
	"apple2-lab/internal/serialtrace"
)

var transcript *serialtrace.Trace

type link struct {
	rw     io.ReadWriteCloser
	serial serial.Port // nil over TCP: the emulator follows the 6551 itself
}

func (l link) setRate(rate int) error {
	if l.serial == nil {
		return nil
	}
	// Bytes still queued in the adapter would otherwise leave at the new
	// rate and arrive as framing errors (found during physical trials).
	if err := l.serial.Drain(); err != nil {
		return err
	}
	return l.serial.SetMode(&serial.Mode{BaudRate: rate, DataBits: 8, Parity: serial.NoParity, StopBits: serial.OneStopBit})
}

type step struct {
	Name   string `json:"name"`
	Pass   bool   `json:"pass"`
	Detail string `json:"detail,omitempty"`
	Millis int64  `json:"ms"`
}

type report struct {
	Rate    int             `json:"rate"`
	Control string          `json:"control"`
	Flags   byte            `json:"flags"`
	Steps   []step          `json:"steps"`
	Info    *a2mon.HSStatus `json:"info,omitempty"`
	Bench   []benchRow      `json:"bench,omitempty"`
	Pass    bool            `json:"pass"`
}

func main() {
	fs := flag.NewFlagSet("a2hs", flag.ExitOnError)
	port := fs.String("port", "", "serial device (physical)")
	listen := fs.String("listen", "", "accept one TCP connection (MAME bitbanger)")
	wait := fs.Duration("wait", 2*time.Minute, "connection / first HELLO wait")
	rate := fs.Int("rate", 115200, "negotiated rate: 115200 or 19200")
	engine := fs.Bool("engine", false, "use the byte-time engine at 19200 (always on at 115200)")
	rtsGate := fs.Bool("rtsgate", false, "deassert RTS around idle dashboard draws (needs host CTS flow control)")
	boot := fs.String("boot", "", "physical: verify and CALL this installed image from 9600 Applesoft")
	entry := fs.Uint("entry", 0x9000, "Applesoft address for -boot")
	basicPace := fs.Duration("basic-pace", 2*time.Millisecond, "Applesoft pacing for -boot")
	top := fs.Bool("top", false, "enable A2TOP before negotiating")
	count := fs.Int("count", 16, "bench/soak repetitions")
	settle := fs.Duration("settle", 125*time.Millisecond, "host wait after changing rate, before confirming")
	out := fs.String("o", "", "JSON report")
	timeout := fs.Duration("timeout", 2*time.Second, "per-request timeout")
	verbose := fs.Bool("v", false, "log retries")
	latency := fs.String("latency", "keep", "FTDI receive latency for this session: keep, 1 (ms, ASYNC_LOW_LATENCY) or default; restored on exit")
	lockPath := fs.String("lock", defaultLock(), "flock held while this process owns the serial device (none: caller holds it)")
	duration := fs.Duration("duration", 10*time.Second, "usbidle: measurement window")
	writeState := fs.Uint("write-state-addr", 0, "wstate: linked hs_wactive address from the verified image")
	zx02Path := fs.String("zx02", "", "zbench: ZX02 compressor (host)")
	corpusDir := fs.String("corpus", "build/zbench/corpus", "zbench: corpus directory")
	zitems := fs.String("items", "maux-kernel,maux-sh,src-asm,fs-blocks,mem-hires,net-pcap,random", "zbench: corpus items")
	zblock := fs.Int("block", 4096, "zbench: uncompressed bytes per compressed block")
	fs.Parse(os.Args[1:])
	args := fs.Args()
	if len(args) == 0 {
		fatal(errors.New("command required: selftest|watchdog|abandon|bad-token|bench|soak|read|info"))
	}
	if *port != "" {
		// Exclusive ownership comes first: no adapter setting changes,
		// not even flag-only ones, without the device lock.
		unlock, err := acquireLock(*lockPath)
		check(err)
		atExit(unlock)
	}
	if args[0] == "latency" {
		// Manual control and crash recovery (no monitor session).
		if *port == "" || len(args) != 2 {
			fatal(errors.New("latency on|off|show|hold|restore needs -port"))
		}
		if args[1] == "hold" {
			// For a scripted session: record the original and set 1 ms
			// without restoring on exit; the script's trap runs restore.
			_, err := applyLatency(*port, "1")
			check(err)
		} else {
			check(ftdiLatency(*port, args[1]))
		}
		runCleanups()
		return
	}
	if *port != "" {
		restore, err := applyLatency(*port, *latency)
		check(err)
		atExit(func() {
			if err := restore(); err != nil {
				fmt.Fprintf(os.Stderr, "a2hs: ADAPTER LATENCY NOT RESTORED: %v (run: a2hs -port %s latency restore)\n", err, *port)
			}
		})
		onSignal = runCleanups
	}
	defer runCleanups()
	if args[0] == "usbidle" {
		// Host cost of the adapter setting with the port open and no traffic.
		if *port == "" {
			fatal(errors.New("usbidle needs -port"))
		}
		p, err := serial.Open(*port, &serial.Mode{BaudRate: 9600, DataBits: 8, Parity: serial.NoParity, StopBits: serial.OneStopBit})
		check(err)
		atExit(func() { p.Close() }) // the port opens exclusively: close before any restore
		p.SetReadTimeout(100 * time.Millisecond)
		pci := usbIRQName(*port)
		reads, buf := 0, make([]byte, 64)
		a := sampleHost(pci)
		for end := time.Now().Add(*duration); time.Now().Before(end); {
			if n, _ := p.Read(buf); n > 0 {
				reads++
			}
		}
		cost := a.to(sampleHost(pci))
		p.Close()
		out, _ := json.Marshal(map[string]any{"latency": *latency, "controller": pci, "data_reads": reads, "cost": cost})
		fmt.Println(string(out))
		return
	}
	ctrl := byte(a2mon.Ctrl115200)
	flags := byte(0)
	switch *rate {
	case 115200:
		flags = a2mon.HSEngine
	case 19200:
		ctrl = a2mon.Ctrl19200
		if *engine {
			flags = a2mon.HSEngine
		}
	case 9600: // the engine without a rate change (comparisons)
		ctrl, flags = a2mon.Ctrl9600, a2mon.HSEngine
	default:
		fatal(errors.New("-rate must be 115200, 19200 or 9600"))
	}
	if *rtsGate {
		flags |= a2mon.HSRTSGate
	}
	if (*port == "") == (*listen == "") {
		fatal(errors.New("exactly one of -port or -listen"))
	}
	if *port != "" {
		benchIRQ = usbIRQName(*port)
	}
	if *out != "" {
		scratchSaveDir = filepath.Dir(*out)
	}
	if *port != "" && *boot == "" && args[0] != "latency" && args[0] != "usbidle" {
		fatal(errors.New("physical use needs -boot IMAGE: every session starts from a verified 9600 Applesoft prompt"))
	}

	var l link
	var err error
	if *port != "" {
		transcript, err = serialtrace.OpenEnv()
		check(err)
		defer transcript.Close()
		p, err := serial.Open(*port, &serial.Mode{BaudRate: 9600, DataBits: 8, Parity: serial.NoParity, StopBits: serial.OneStopBit})
		check(err)
		p.SetReadTimeout(100 * time.Millisecond)
		l = link{rw: p, serial: p}
		atExit(func() { p.Close() }) // before the latency restore (cleanups run newest first)
	} else {
		ln, err := net.Listen("tcp", *listen)
		check(err)
		ln.(*net.TCPListener).SetDeadline(time.Now().Add(*wait))
		conn, err := ln.Accept()
		ln.Close()
		check(err)
		l = link{rw: conn}
	}
	defer l.rw.Close()
	if *boot != "" {
		image, err := os.ReadFile(*boot)
		check(err)
		basic := applesoft.New(transcript.Wrap(l.rw, "basic"), *basicPace)
		basic.Trace = transcript
		if *entry == 0x8100 && *zx02Path != "" {
			var end int
			text, err := basic.Line("PRINT PEEK(109)+256*PEEK(110)")
			check(err)
			_, err = fmt.Sscan(text, &end)
			check(err)
			if end+256 > 0x1000 {
				fatal(fmt.Errorf("Applesoft program at $%04X overlaps combined compressed-input scratch", end))
			}
		}
		check(basic.Verify(uint16(*entry), image[:applesoft.EntryBytes]))
		check(basic.Enter(uint16(*entry)))
		time.Sleep(50 * time.Millisecond)
	}
	c := a2mon.NewObservedClient(transcript.Wrap(l.rw, "a2mon"), transcript)
	c.Timeout = *timeout
	retries := 0 // any retry means a lost or damaged frame: the selftest fails on it
	c.Log = func(f string, a ...any) {
		if strings.HasPrefix(f, "a2mon: retry") {
			retries++
			if retries <= 3 {
				fmt.Fprintf(os.Stderr, f+"\n", a...)
			}
		}
		if *verbose {
			fmt.Fprintf(os.Stderr, f+"\n", a...)
		}
	}
	var h *a2mon.Hello
	var hs bool
	deadline := time.Now().Add(*wait)
	for {
		c.Retries = 0
		h, hs, err = c.HelloHS()
		if err == nil || time.Now().After(deadline) {
			break
		}
	}
	check(err)
	c.Retries = 4
	if !hs || !h.BaudSwitch || !h.Diskless {
		fatal(fmt.Errorf("monitor at $%04X does not advertise the high-speed extension (HELLO flag bit 6)", h.Load))
	}
	if h.HighSpeed && h.NativeTCP && h.Load == 0x8100 {
		stagingBase = 0x1000
	}
	if *top {
		_, err := c.Dashboard(a2mon.TopOn)
		check(err)
	}
	rep := &report{Rate: *rate, Control: fmt.Sprintf("$%02X", ctrl), Flags: flags, Pass: true}
	run := func(name string, fn func() error) bool {
		start := time.Now()
		err := fn()
		s := step{Name: name, Pass: err == nil, Millis: time.Since(start).Milliseconds()}
		if err != nil {
			s.Detail = err.Error()
			rep.Pass = false
		}
		rep.Steps = append(rep.Steps, s)
		st := "PASS"
		if !s.Pass {
			st = "FAIL"
		}
		fmt.Printf("%s %-34s %s\n", st, name, s.Detail)
		if os.Getenv("A2HS_DEBUG") != "" && h.Dashboard {
			if t, err := c.Dashboard(a2mon.TopSnapshot); err == nil {
				fmt.Printf("     counters: uart %d overruns %d crc %d replays %d fields %d\n", t.UART, t.Overruns, t.CRC, t.Replays, t.Draws)
			}
		}
		return s.Pass
	}
	finish := func() {
		if *out != "" {
			b, _ := json.MarshalIndent(rep, "", "  ")
			check(os.MkdirAll(filepath.Dir(*out), 0o755))
			check(os.WriteFile(*out, b, 0o644))
		}
		if !rep.Pass {
			runCleanups()
			os.Exit(1)
		}
	}

	switch args[0] {
	case "lines", "rtsprobe", "dtrprobe":
		// Base-rate diagnostics: no negotiation, return to BASIC after.
		if args[0] == "lines" {
			run("host modem lines", func() error { return printLines(l) })
		} else if args[0] == "rtsprobe" {
			run("6551 RTS -> host CTS", func() error { return rtsProbe(c, l, h.Slot, 0x03) })
		} else {
			run("6551 DTR -> host lines", func() error { return rtsProbe(c, l, h.Slot, 0x0A) })
		}
		if l.serial != nil {
			run("EXIT to 9600 BASIC", c.ExitToApplesoft)
		}
		finish()
		return
	case "abandon", "bad-token":
		run("rollback: "+args[0], func() error { return rollbackTrial(c, l, ctrl, flags, args[0], *settle) })
		finish()
		return
	}
	if args[0] == "wstate" {
		if *writeState < uint(h.Load) || *writeState >= uint(h.End) {
			fatal(errors.New("wstate requires the exact linked hs_wactive address from this monitor"))
		}
		if !run("entry cleared previous write session", func() error { return checkWriteState(c, uint16(*writeState), 0) }) ||
			!run("seed write-session state through reversible CALL", func() error { return seedWriteState(c, uint16(*writeState)) }) {
			finish()
			return
		}
	}
	if !run(fmt.Sprintf("negotiate %d (control %s)", *rate, rep.Control), func() error {
		return negotiate(c, l, ctrl, flags, *settle)
	}) {
		finish()
		return
	}
	wireRate = 9600
	if r, ok := a2mon.RateForControl(ctrl); ok {
		wireRate = r
	}
	exit := func() error {
		if err := c.ExitAndRestore(func() error { return l.setRate(9600) }); err != nil {
			if l.serial == nil {
				return err
			}
			return errors.Join(err, passiveRecovery(c, l))
		}
		return nil
	}
	if l.serial == nil {
		exit = c.Exit // MAME: no BASIC console on the socket
	}
	switch args[0] {
	case "wstate":
		run("rate change cleared seeded write-session state", func() error { return checkWriteState(c, uint16(*writeState), 0) })
		run("leave an active WBEGIN for the next entry to clear", func() error {
			_, err := c.Do(a2mon.CmdHS, []byte{a2mon.HSWBegin, 0, scratchBase >> 8, 16, 0})
			if err != nil {
				return err
			}
			return checkWriteState(c, uint16(*writeState), 1)
		})
		run("EXIT acknowledged at the fast rate", exit)
	case "coexist":
		run("interleave TCP, staged IPv4 and streamed WRITE", func() error { return coexist(c, h) })
		run("EXIT acknowledged at the fast rate", exit)
	case "selftest":
		selftest(c, run, *count)
		if *zx02Path != "" {
			run("DECOMP 16 KiB, malformed and ranges", func() error {
				return withStaging(c, func() error {
					return withScratch(c, scratchSaveDir, func() error { return decompChecks(c, *zx02Path, *corpusDir) })
				})
			})
		}
		run("engine counters", func() error {
			info, err := c.HSInfo()
			rep.Info = info
			if err != nil {
				return err
			}
			fmt.Printf("engine: %d frames, %d rejected, %d benign flag overruns\n", info.Frames, info.Errors, info.FlagOverruns)
			// Exactly one rejected frame: the deliberately damaged one.
			wantErrors := uint16(0)
			if info.Engine {
				wantErrors = 1
			}
			if info.Engine != (flags&a2mon.HSEngine != 0) || info.Control != ctrl || info.Errors != wantErrors || (info.Engine && info.Frames == 0) {
				return fmt.Errorf("unexpected engine state %+v", info)
			}
			return nil
		})
		run("A2TOP UART counters", func() error {
			st, err := c.Dashboard(a2mon.TopSnapshot)
			if err != nil {
				return err
			}
			fmt.Printf("A2TOP rx %d tx %d uart %d overruns %d crc %d replays %d\n", st.RX, st.TX, st.UART, st.Overruns, st.CRC, st.Replays)
			if st.UART != 0 || st.Overruns != 0 {
				return fmt.Errorf("%d UART errors, %d overruns", st.UART, st.Overruns)
			}
			return nil
		})
		run("no host retries", func() error {
			if retries != 0 {
				return fmt.Errorf("%d retries", retries)
			}
			return nil
		})
		run("EXIT acknowledged at the fast rate", exit)
	case "wabort":
		// A streamed WRITE abandoned mid-burst (host gone): the monitor
		// must return to 9600 BASIC; the frames sent are the possibly
		// modified range, which the session's restore stage rewrites.
		run("WBEGIN then 24 of 67 frames", func() error {
			if _, err := c.Do(a2mon.CmdHS, []byte{a2mon.HSWBegin, scratchBase & 0xFF, scratchBase >> 8, 0, scratchLen >> 8}); err != nil {
				return err
			}
			data := bytes.Repeat([]byte{0x5A}, a2mon.HSChunk)
			for k := 0; k < 24; k++ {
				f := a2mon.EncodeData(byte(k), uint16(k*a2mon.HSChunk), data)
				if _, err := c.RawWrite(append(f, 0x7E)); err != nil {
					return err
				}
			}
			fmt.Printf("possibly modified: $%04X-$%04X\n", scratchBase, scratchBase+24*a2mon.HSChunk-1)
			return nil
		})
		if l.serial != nil {
			run("9600 watchdog return", func() error {
				l.serial.Drain()
				return passiveRecovery(c, l)
			})
		}
	case "wrongrate":
		// Bytes at 9600 into the 115200 receiver: framing errors, then a
		// stale FE flag with nothing to read. The receiver must treat that
		// as idle and the watchdog must still return to 9600 BASIC.
		run("64 bytes sent at 9600", func() error {
			if l.serial == nil {
				return errors.New("needs a serial port")
			}
			if err := l.serial.SetMode(&serial.Mode{BaudRate: 9600, DataBits: 8, Parity: serial.NoParity, StopBits: serial.OneStopBit}); err != nil {
				return err
			}
			if _, err := c.RawWrite(bytes.Repeat([]byte{0x33}, 64)); err != nil {
				return err
			}
			return l.serial.Drain()
		})
		run("9600 watchdog return", func() error { return passiveRecovery(c, l) })
	case "truncate":
		// A frame cut off mid-body at the fast rate, then a host disconnect:
		// the in-frame watchdog must still return to 9600 BASIC.
		run("truncated frame sent", func() error {
			f := a2mon.Encode(0x5A, a2mon.CmdEcho, bytes.Repeat([]byte{0x33}, 100))
			_, err := c.RawWrite(f[:40])
			return err
		})
		if l.serial != nil {
			run("9600 watchdog return", func() error { return passiveRecovery(c, l) })
		}
	case "watchdog":
		// Leave the monitor waiting at the fast rate with no traffic.
		// It must restore 9600 and return to BASIC on its own (~28.6 s).
		run("silent after confirmation", func() error { return nil })
		if l.serial != nil {
			run("9600 watchdog return", func() error { return passiveRecovery(c, l) })
		}
	case "bench":
		var rows []benchRow
		err := withScratch(c, scratchSaveDir, func() (e error) { rows, e = bench(c, *count); return })
		rep.Bench = rows
		run("bench", func() error { return err })
		run("A2TOP UART counters", func() error { return topClean(c) })
		run("no host retries", func() error { return noRetries(retries) })
		run("EXIT acknowledged at the fast rate", exit)
	case "soak":
		run(fmt.Sprintf("soak %d exchanges", *count), func() error { return soak(c, *count) })
		run("A2TOP UART counters", func() error { return topClean(c) })
		run("no host retries", func() error { return noRetries(retries) })
		run("EXIT acknowledged at the fast rate", exit)
	case "redraw":
		// Dashboard cost at the fast rate: the host-driven full repaint.
		run("REDRAW x16", func() error {
			start := time.Now()
			for i := 0; i < 16; i++ {
				if err := c.HSRedraw(); err != nil {
					return err
				}
			}
			fmt.Printf("REDRAW mean round trip %s\n", (time.Since(start) / 16).Round(10*time.Microsecond))
			return nil
		})
		run("A2TOP UART counters", func() error { return topClean(c) })
		run("EXIT acknowledged at the fast rate", exit)
	case "read":
		if len(args) != 4 {
			fatal(errors.New("read ADDR LEN FILE"))
		}
		a, n := hexArg(args[1]), int(hexArg(args[2]))
		run("stream read", func() error {
			data, err := c.ReadStream(a, n, false)
			if err != nil {
				return err
			}
			sum := sha256.Sum256(data)
			fmt.Printf("%d bytes from $%04X, SHA-256 %x\n", len(data), a, sum)
			return os.WriteFile(args[3], data, 0o644)
		})
		run("EXIT acknowledged at the fast rate", exit)
	case "ladder":
		// Progressive physical first contact: single bytes first, then
		// larger frames and streams; stop at the first failure.
		ladder(c, run)
		run("A2TOP UART counters", func() error { return topClean(c) })
		run("no host retries", func() error {
			if retries != 0 {
				return fmt.Errorf("%d retries", retries)
			}
			return nil
		})
		run("EXIT acknowledged at the fast rate", exit)
	case "zbench":
		if flags&a2mon.HSEngine == 0 {
			fatal(errors.New("zbench needs the byte-time engine (-engine at 19200)"))
		}
		// Raw vs ZX02-compressed streamed writes of real artifacts into
		// scratch, staging at $8100-$8FFF (both restored afterwards).
		var rows []zrow
		run("compressed transfer bench", func() error {
			return withStaging(c, func() error {
				return withScratch(c, scratchSaveDir, func() (e error) {
					rows, e = zbench(c, *zx02Path, *corpusDir, strings.Split(*zitems, ","), *zblock)
					return
				})
			})
		})
		if *out != "" {
			b, _ := json.MarshalIndent(rows, "", "  ")
			os.WriteFile(strings.TrimSuffix(*out, ".json")+"-rows.json", b, 0o644)
		}
		run("A2TOP UART counters", func() error { return topClean(c) })
		run("no host retries", func() error { return noRetries(retries) })
		run("EXIT acknowledged at the fast rate", exit)
	case "profile":
		// A fixed workload between timing marks 1 and 2 ($037C): MAME's
		// A2_PROFILE_START=mark:1 / STOP=mark:2 trace exactly this window.
		run("profiled workload", func() error { return profileWorkload(c) })
		run("EXIT acknowledged at the fast rate", exit)
	case "wtest":
		// One 16 KiB streamed write (diagnostics), no backup.
		run("stream WRITE 16 KiB", func() error {
			data := make([]byte, scratchLen)
			for i := range data {
				data[i] = byte(i*7 + i>>8)
			}
			r, err := c.WriteStream(scratchBase, data, wireRate, 0)
			if r != nil {
				fmt.Printf("%+v\n", *r)
			}
			return err
		})
		run("EXIT acknowledged at the fast rate", exit)
	case "info":
		run("info", func() error {
			info, err := c.HSInfo()
			rep.Info = info
			if err == nil {
				b, _ := json.MarshalIndent(info, "", "  ")
				fmt.Println(string(b))
			}
			return err
		})
		run("EXIT acknowledged at the fast rate", exit)
	default:
		fatal(fmt.Errorf("unknown command %q", args[0]))
	}
	finish()
}

// negotiate: query at 9600, prepare v2 (ACK at 9600), switch the host,
// confirm the same nonce at the new rate. Any failure rolls back to the
// passive 9600 recovery path.
func negotiate(c *a2mon.Client, l link, ctrl, flags byte, settle time.Duration) error {
	before, err := c.Baud(a2mon.BaudQuery, [4]byte{})
	if err != nil {
		return err
	}
	if before.Control != a2mon.Ctrl9600 || before.EntryControl != a2mon.Ctrl9600 || before.Command != 0x0b || before.State != 0 {
		return fmt.Errorf("unexpected 9600 UART state: %+v", before)
	}
	var nonce [4]byte
	if _, err := rand.Read(nonce[:]); err != nil {
		return err
	}
	rate, _ := a2mon.RateForControl(ctrl)
	transcript.Emit(serialtrace.Event{Kind: "operation", Operation: fmt.Sprintf("%d baud", rate), Text: "Prepare v2 at 9600, synchronize and confirm"})
	start := time.Now()
	prepared, err := c.BaudPrepareV2(nonce, ctrl, flags)
	if err != nil {
		return errors.Join(err, passiveRecovery(c, l))
	}
	if prepared != before {
		return errors.Join(fmt.Errorf("prepare changed state before acknowledgement: %+v", prepared), passiveRecovery(c, l))
	}
	if err := l.setRate(rate); err != nil {
		return errors.Join(err, passiveRecovery(c, l))
	}
	time.Sleep(settle)
	confirmed, err := c.Baud(a2mon.BaudConfirm, nonce)
	if err != nil {
		return errors.Join(err, passiveRecovery(c, l))
	}
	if confirmed.State != 2 || confirmed.Control != ctrl || confirmed.Command != 0x0b ||
		confirmed.EntryCommand != before.EntryCommand || confirmed.EntryControl != before.EntryControl {
		return errors.Join(fmt.Errorf("unexpected fast UART state: %+v", confirmed), passiveRecovery(c, l))
	}
	transcript.Emit(serialtrace.Event{Kind: "session", Operation: fmt.Sprintf("%d baud confirmed", rate), Result: "ok", Duration: time.Since(start)})
	fmt.Printf("control $%02X->$%02X, %d confirmed in %s\n", before.Control, confirmed.Control, rate, time.Since(start).Round(time.Millisecond))
	return nil
}

// rollbackTrial: "abandon" never switches the host; "bad-token" switches
// and confirms a wrong nonce. Both must end at the 9600 BASIC prompt.
func rollbackTrial(c *a2mon.Client, l link, ctrl, flags byte, mode string, settle time.Duration) error {
	var nonce [4]byte
	rand.Read(nonce[:])
	if _, err := c.BaudPrepareV2(nonce, ctrl, flags); err != nil {
		return errors.Join(err, passiveRecovery(c, l))
	}
	if mode == "bad-token" {
		rate, _ := a2mon.RateForControl(ctrl)
		if err := l.setRate(rate); err != nil {
			return errors.Join(err, passiveRecovery(c, l))
		}
		time.Sleep(settle)
		nonce[0] ^= 1
		_, err := c.Baud(a2mon.BaudConfirm, nonce)
		var se *a2mon.StatusError
		if !errors.As(err, &se) || se.Status != a2mon.StUnavail {
			return errors.Join(fmt.Errorf("wrong nonce not refused: %v", err), passiveRecovery(c, l))
		}
	}
	if l.serial == nil {
		return nil // MAME: the regression checks the BASIC screen instead
	}
	return passiveRecovery(c, l)
}

func passiveRecovery(c *a2mon.Client, l link) error {
	if l.serial == nil {
		return nil
	}
	start := time.Now()
	c.ExpectApplesoft()
	err := l.setRate(9600)
	if err == nil {
		err = c.WaitForApplesoft(40 * time.Second)
	}
	result := "ok"
	if err != nil {
		result = "error"
	}
	transcript.Emit(serialtrace.Event{Kind: "recovery", Operation: "Fast-rate watchdog return", Result: result, Duration: time.Since(start)})
	if err == nil {
		fmt.Printf("9600-baud Applesoft prompt after %s\n", time.Since(start).Round(time.Millisecond))
	}
	return err
}

// selftest: exchanges that stress the receive deadline (back-to-back
// escapes, maximum frames, every byte value), memory paths and recovery.
func selftest(c *a2mon.Client, run func(string, func() error) bool, count int) {
	run("ECHO every byte value and size", func() error {
		for _, n := range []int{1, 2, 3, 31, 64, 128, 200, a2mon.MaxPeek} {
			for k := 0; k < 3; k++ {
				data := make([]byte, n)
				for i := range data {
					data[i] = byte(i*131 + k*17 + n)
				}
				if err := echoOnce(c, data); err != nil {
					return fmt.Errorf("%d bytes: %w", n, err)
				}
			}
		}
		return nil
	})
	run("ECHO back-to-back escapes", func() error {
		for _, fill := range []byte{0x7E, 0x7D} {
			data := bytes.Repeat([]byte{fill}, a2mon.MaxPeek) // 498 wire bytes, all escaped
			if err := echoOnce(c, data); err != nil {
				return fmt.Errorf("fill %02X: %w", fill, err)
			}
		}
		mixed := make([]byte, a2mon.MaxPeek)
		for i := range mixed {
			mixed[i] = []byte{0x7E, 0x00, 0x7D, 0xFF}[i%4]
		}
		return echoOnce(c, mixed)
	})
	run("POKE PEEK CALL restore", func() (err error) {
		const scratch = 0x0300
		code := []byte{0xa9, 0x5a, 0x8d, 0x08, 0x03, 0x60}
		old, err := c.Peek(scratch, 9, false)
		if err != nil {
			return err
		}
		defer func() {
			if r := c.Poke(scratch, old, false); r != nil && err == nil {
				err = r
			}
		}()
		if err := c.Poke(scratch, code, false); err != nil {
			return err
		}
		if _, err := c.Call(scratch, a2mon.Regs{}); err != nil {
			return err
		}
		got, err := c.Peek(scratch+8, 1, false)
		if err != nil || got[0] != 0x5a {
			return fmt.Errorf("CALL result %v %v", got, err)
		}
		return nil
	})
	run("stream READ matches PEEK", func() error {
		const base, n = 0x0800, 4096
		got, err := c.ReadStream(base, n, false)
		if err != nil {
			return err
		}
		for off := 0; off < n; off += a2mon.MaxPeek {
			k := min(a2mon.MaxPeek, n-off)
			ref, err := c.Peek(uint16(base+off), k, false)
			if err != nil {
				return err
			}
			if !bytes.Equal(ref, got[off:off+k]) {
				return fmt.Errorf("stream and PEEK differ near $%04X", base+off)
			}
		}
		return nil
	})
	run("stream READ refuses I/O", func() error {
		_, err := c.ReadStream(0xBF00, 0x200, false)
		var se *a2mon.StatusError
		if !errors.As(err, &se) || se.Status != a2mon.StIOProt {
			return fmt.Errorf("I/O range answered %v", err)
		}
		return nil
	})
	run("damaged frame rejected, next accepted", func() error {
		bad := a2mon.Encode(0xEE, a2mon.CmdEcho, []byte{1, 2, 3})
		bad[len(bad)-1] ^= 0xFF
		if _, err := c.RawWrite(bad); err != nil {
			return err
		}
		return echoOnce(c, []byte{0x7E, 0x7D, 0x11})
	})
	run("stream WRITE 16 KiB + VERIFY", func() error {
		return withScratch(c, scratchSaveDir, func() error {
			data := make([]byte, scratchLen)
			rand.Read(data)
			copy(data[100:], bytes.Repeat([]byte{0x7E, 0x7D}, 300))
			r, err := c.WriteStream(scratchBase, data, wireRate, 0)
			if err != nil {
				return err
			}
			got, err := c.ReadStream(scratchBase, scratchLen, false)
			if err != nil {
				return err
			}
			if !bytes.Equal(got, data) {
				return errors.New("read-back differs")
			}
			if r.Resent != 0 || r.BadFrames != 0 {
				return fmt.Errorf("clean link resent %d: %+v", r.Resent, *r)
			}
			return nil
		})
	})
	// Single-frame writes of 32 and 33 bytes carry the header check bytes
	// $7D and $7E, which go escaped on the wire.
	run("stream WRITE with escaped header checks", func() error {
		return withScratch(c, scratchSaveDir, func() error {
			for _, n := range []int{32, 33} {
				data := make([]byte, n)
				rand.Read(data)
				if _, err := c.WriteStream(scratchBase, data, wireRate, 0); err != nil {
					return fmt.Errorf("%d bytes: %w", n, err)
				}
				got, err := c.ReadStream(scratchBase, n, false)
				if err != nil {
					return err
				}
				if !bytes.Equal(got, data) {
					return fmt.Errorf("%d bytes: read-back differs", n)
				}
			}
			return nil
		})
	})
	run("stream WRITE faults and ranges", func() error {
		return withScratch(c, scratchSaveDir, func() error { return writeFaults(c) })
	})
	run(fmt.Sprintf("echo soak %d", count), func() error { return soak(c, count) })
	// Requests after random pauses start at arbitrary points of the idle
	// tick, the deferred watchdog path and (with -rtsgate) the gated draw.
	run(fmt.Sprintf("jittered idle %d", count), func() error {
		var r [1]byte
		data := []byte{0x7E, 0x42, 0x7D, 0x00, 0xFF}
		for i := 0; i < count; i++ {
			rand.Read(r[:])
			time.Sleep(time.Duration(r[0]%16) * time.Millisecond)
			if err := echoOnce(c, data); err != nil {
				return fmt.Errorf("exchange %d: %w", i, err)
			}
		}
		return nil
	})
}

func profileWorkload(c *a2mon.Client) error {
	const mark = 0x037C
	if err := c.Poke(mark, []byte{1}, false); err != nil {
		return err
	}
	payload := make([]byte, a2mon.MaxPeek)
	for i := range payload {
		payload[i] = byte(i*73 + 17)
	}
	escapes := bytes.Repeat([]byte{0x7E, 0x7D}, a2mon.MaxPeek/2)
	for i := 0; i < 8; i++ {
		if err := echoOnce(c, payload); err != nil {
			return err
		}
	}
	for i := 0; i < 2; i++ {
		if err := echoOnce(c, escapes); err != nil {
			return err
		}
	}
	for i := 0; i < 4; i++ {
		if err := c.Poke(scratchBase, payload[:247], false); err != nil {
			return err
		}
		if _, err := c.Peek(scratchBase, 249, false); err != nil {
			return err
		}
	}
	if _, err := c.ReadStream(0x0800, 4096, false); err != nil {
		return err
	}
	return c.Poke(mark, []byte{2}, false)
}

func noRetries(n int) error {
	if n != 0 {
		return fmt.Errorf("%d retries", n)
	}
	return nil
}

func topClean(c *a2mon.Client) error {
	st, err := c.Dashboard(a2mon.TopSnapshot)
	if err != nil {
		return err
	}
	fmt.Printf("A2TOP rx %d tx %d uart %d overruns %d crc %d replays %d\n", st.RX, st.TX, st.UART, st.Overruns, st.CRC, st.Replays)
	if st.UART != 0 || st.Overruns != 0 || st.CRC != 0 {
		return fmt.Errorf("%d UART errors, %d overruns, %d CRC failures", st.UART, st.Overruns, st.CRC)
	}
	return nil
}

func ladder(c *a2mon.Client, run func(string, func() error) bool) {
	for _, n := range []int{1, 2, 4, 8, 16, 32, 64, 128, 200, a2mon.MaxPeek} {
		if !run(fmt.Sprintf("echo %d bytes x8", n), func() error {
			for k := 0; k < 8; k++ {
				data := make([]byte, n)
				for i := range data {
					data[i] = byte(i*37 + k*11 + n)
				}
				if err := echoOnce(c, data); err != nil {
					return err
				}
			}
			return nil
		}) {
			return
		}
	}
	if !run("echo all-escape 249 bytes x4", func() error {
		for k := 0; k < 4; k++ {
			if err := echoOnce(c, bytes.Repeat([]byte{0x7E, 0x7D}, 124)); err != nil {
				return err
			}
		}
		return nil
	}) {
		return
	}
	for _, n := range []int{247, 1024, 4096, 16384} {
		if !run(fmt.Sprintf("stream READ %d = PEEK", n), func() error {
			got, err := c.ReadStream(0x0800, n, false)
			if err != nil {
				return err
			}
			for off := 0; off < n; off += a2mon.MaxPeek {
				k := min(a2mon.MaxPeek, n-off)
				ref, err := c.Peek(uint16(0x0800+off), k, false)
				if err != nil {
					return err
				}
				if !bytes.Equal(ref, got[off:off+k]) {
					return fmt.Errorf("differs near $%04X", 0x0800+off)
				}
			}
			return nil
		}) {
			return
		}
	}
}

func printLines(l link) error {
	if l.serial == nil {
		return errors.New("modem lines need a serial port")
	}
	b, err := l.serial.GetModemStatusBits()
	if err != nil {
		return err
	}
	fmt.Printf("host inputs: CTS=%v DSR=%v DCD=%v RI=%v\n", b.CTS, b.DSR, b.DCD, b.RI)
	return nil
}

// rtsProbe CALLs a 21-byte routine at $0300 that writes 6551 command $03
// (TIC=00: RTS high), waits ~0.32 s, then restores $0B. The host samples
// CTS throughout. Scratch bytes are restored afterwards. slot is the SSC
// slot from HELLO; the command register is $C08A+slot*16.
func rtsProbe(c *a2mon.Client, l link, slot int, probe byte) (err error) {
	if l.serial == nil {
		return errors.New("rtsprobe needs a serial port")
	}
	if slot < 1 || slot > 7 {
		return fmt.Errorf("monitor reports SSC slot %d", slot)
	}
	const scratch = 0x0300
	cmd := byte(0x8A + slot*16) // low byte of the slot's 6551 command register
	code := []byte{0xA9, probe, 0x8D, cmd, 0xC0, 0xA2, 0x00, 0xA0, 0x00, 0x88, 0xD0, 0xFD, 0xCA, 0xD0, 0xFA,
		0xA9, 0x0B, 0x8D, cmd, 0xC0, 0x60}
	old, err := c.Peek(scratch, len(code), false)
	if err != nil {
		return err
	}
	defer func() {
		if r := c.Poke(scratch, old, false); r != nil && err == nil {
			err = r
		}
	}()
	if err := c.Poke(scratch, code, false); err != nil {
		return err
	}
	before, err := l.serial.GetModemStatusBits()
	if err != nil {
		return err
	}
	type sample struct {
		at            time.Duration
		cts, dsr, dcd bool
	}
	var samples []sample
	done := make(chan error, 1)
	start := time.Now()
	go func() { _, err := c.Call(scratch, a2mon.Regs{}); done <- err }()
	for {
		select {
		case err := <-done:
			after, _ := l.serial.GetModemStatusBits()
			low, dsrLow, dcdLow := 0, 0, 0
			for _, s := range samples {
				if !s.cts {
					low++
				}
				if !s.dsr {
					dsrLow++
				}
				if !s.dcd {
					dcdLow++
				}
			}
			fmt.Printf("command $%02X: before CTS/DSR/DCD %v/%v/%v, after %v/%v/%v; off during CALL: CTS %d DSR %d DCD %d of %d samples\n",
				probe, before.CTS, before.DSR, before.DCD, after.CTS, after.DSR, after.DCD, low, dsrLow, dcdLow, len(samples))
			if err != nil {
				return err
			}
			if probe == 0x0A {
				return nil // informational: which host inputs follow DTR
			}
			if low == 0 {
				return errors.New("host CTS never dropped: 6551 RTS does not reach host CTS (RTS gating unavailable)")
			}
			return nil
		case <-time.After(5 * time.Millisecond):
			b, err := l.serial.GetModemStatusBits()
			if err == nil {
				samples = append(samples, sample{time.Since(start), b.CTS, b.DSR, b.DCD})
			}
		}
	}
}

// writeFaults: a good frame, a frame with a bad CRC (stored, then
// rejected), a frame past the declared range (refused before any store)
// and protected destinations. The bad frame's range must be reported as
// possibly modified, never as verified.
func writeFaults(c *a2mon.Client) error {
	const n = 600
	b, err := c.Do(a2mon.CmdHS, []byte{a2mon.HSWBegin, scratchBase & 0xFF, scratchBase >> 8, n & 0xFF, n >> 8})
	if err != nil {
		return err
	}
	if len(b) != 3 {
		return fmt.Errorf("WBEGIN % X", b)
	}
	good := bytes.Repeat([]byte{0xA5}, 247)
	for _, f := range [][]byte{
		a2mon.EncodeData(1, 0, good),
		a2mon.EncodeDataBadCRC(2, 247, good),
		a2mon.EncodeData(3, 500, good), // 500+247 > 600: refused
		{0x7E, 0x7E},
	} {
		if _, err := c.RawWrite(f); err != nil {
			return err
		}
	}
	a, err := c.Do(a2mon.CmdHS, []byte{a2mon.HSWAck})
	if err != nil {
		return err
	}
	if len(a) != 5 || a[0] != 1 || a[1] != 1 || a[2] != 1 || a[3] != 0 || a[4] != 0 {
		return fmt.Errorf("WACK % X, want 1 good (offset 0), 1 bad, 1 refused", a)
	}
	if _, err := c.Do(a2mon.CmdHS, []byte{a2mon.HSWEnd}); err != nil {
		return err
	}
	// A data frame outside a stream is an unknown command, not a write.
	if _, err := c.Do(a2mon.CmdHSData, []byte{0, 0, 0, 1}); !isStatus(err, a2mon.StBadCmd) {
		return fmt.Errorf("data frame outside a stream answered %v", err)
	}
	for _, p := range []struct {
		addr uint16
		n    int
		st   byte
	}{{0x01F0, 32, a2mon.StSelf}, {0x8FF0, 32, a2mon.StSelf}, {0xBFF0, 32, a2mon.StIOProt}, {0xFFF0, 32, a2mon.StBadLen}} {
		_, err := c.Do(a2mon.CmdHS, []byte{a2mon.HSWBegin, byte(p.addr), byte(p.addr >> 8), byte(p.n), byte(p.n >> 8)})
		if !isStatus(err, p.st) {
			return fmt.Errorf("WBEGIN $%04X+%d answered %v, want status %d", p.addr, p.n, err, p.st)
		}
	}
	return nil
}

func isStatus(err error, st byte) bool {
	var se *a2mon.StatusError
	return errors.As(err, &se) && se.Status == st
}

func echoOnce(c *a2mon.Client, data []byte) error {
	got, err := c.Do(a2mon.CmdEcho, data)
	if err != nil {
		return err
	}
	if !bytes.Equal(got, data) {
		return errors.New("echo differs")
	}
	return nil
}

func soak(c *a2mon.Client, count int) error {
	sizes := []int{1, 17, 64, 127, 128, 200, 247, a2mon.MaxPeek}
	tx, rx := sha256.New(), sha256.New()
	for i := 0; i < count; i++ {
		data := make([]byte, sizes[i%len(sizes)])
		for k := range data {
			data[k] = byte(i*29 + k)
		}
		got, err := c.Do(a2mon.CmdEcho, data)
		if err != nil {
			return fmt.Errorf("exchange %d: %w", i, err)
		}
		tx.Write(data)
		rx.Write(got)
	}
	if !bytes.Equal(tx.Sum(nil), rx.Sum(nil)) {
		return errors.New("soak digests differ")
	}
	fmt.Printf("soak SHA-256 %x\n", tx.Sum(nil))
	return nil
}

type benchRow struct {
	Host    hostCost `json:"host"`
	Name    string   `json:"name"`
	Bytes   int      `json:"bytes"`
	Seconds float64  `json:"seconds"`
	Rate    float64  `json:"bytes_per_second"`
}

// Write tests use only [scratchBase, scratchBase+scratchLen): the hi-res
// pages, free while the monitor runs from Applesoft. withScratch saves
// the original bytes (also to a file) and restores them afterwards with a
// streamed write and a VERIFY CRC.
const (
	scratchBase = 0x2000
	scratchLen  = 0x4000
)

var wireRate = 9600       // set after negotiation; sizes WACK deadlines
var benchIRQ string       // the adapter's USB controller, for host-cost rows
var scratchSaveDir string // every scratch backup is also written here (-o directory)

func withScratch(c *a2mon.Client, saveDir string, fn func() error) (failure error) {
	orig, err := c.ReadStream(scratchBase, scratchLen, false)
	if err != nil {
		return fmt.Errorf("scratch backup: %w", err)
	}
	if saveDir != "" {
		name := filepath.Join(saveDir, fmt.Sprintf("scratch-%04X-%s.bin", scratchBase, time.Now().Format("150405")))
		if err := os.WriteFile(name, orig, 0o644); err != nil {
			return err
		}
	}
	defer func() {
		r, err := c.WriteStream(scratchBase, orig, wireRate, 0)
		if r != nil {
			fmt.Printf("scratch restore: %d frames, %d resent, %d bad, %d refused, %d bursts\n", r.Frames, r.Resent, r.BadFrames, r.Refused, r.Bursts)
		}
		if err == nil && r.CRC != a2mon.CRC16(orig) {
			err = errors.New("restore CRC differs")
		}
		if err != nil {
			failure = errors.Join(failure, fmt.Errorf("SCRATCH RESTORE FAILED at $%04X (+%d): %w", scratchBase, scratchLen, err))
			return
		}
		fmt.Printf("scratch $%04X-$%04X restored and verified (CRC %04X)\n", scratchBase, scratchBase+scratchLen-1, r.CRC)
	}()
	return fn()
}

var stagingBase uint16 = 0x8100 // standalone HS image staging range

const stagingLen = 0x0F00

// withStaging saves and restores the staging buffer like withScratch.
func withStaging(c *a2mon.Client, fn func() error) (failure error) {
	orig, err := c.ReadStream(stagingBase, stagingLen, false)
	if err != nil {
		return fmt.Errorf("staging backup: %w", err)
	}
	if scratchSaveDir != "" {
		os.WriteFile(filepath.Join(scratchSaveDir, fmt.Sprintf("staging-%04X-%s.bin", stagingBase, time.Now().Format("150405"))), orig, 0o644)
	}
	defer func() {
		if _, err := c.WriteStream(stagingBase, orig, wireRate, 0); err != nil {
			failure = errors.Join(failure, fmt.Errorf("STAGING RESTORE FAILED at $%04X: %w", stagingBase, err))
			return
		}
		fmt.Printf("staging $%04X-$%04X restored and verified\n", stagingBase, stagingBase+stagingLen-1)
	}()
	return fn()
}

type zrow struct {
	Item          string  `json:"item"`
	Bytes         int     `json:"bytes"`
	RawSeconds    float64 `json:"raw_seconds"`
	RawRate       float64 `json:"raw_bytes_per_second"`
	ZSeconds      float64 `json:"zx02_seconds"`
	ZRate         float64 `json:"zx02_bytes_per_second"`
	WireBytes     int     `json:"zx02_wire_payload_bytes"`
	RawBlocks     int     `json:"raw_fallback_blocks"`
	Blocks        int     `json:"blocks"`
	DecodeSeconds float64 `json:"decode_seconds"`
	SendSeconds   float64 `json:"send_seconds"`
	VerifySeconds float64 `json:"final_verify_seconds"`
	DecodeRetries int     `json:"decode_retries"`
}

func zx02Compressor(zx02 string) (a2mon.Compressor, func(), error) {
	tmp, err := os.MkdirTemp("", "a2hs-zx02-")
	if err != nil {
		return nil, nil, err
	}
	return func(b []byte) ([]byte, error) {
		in, out := filepath.Join(tmp, "in"), filepath.Join(tmp, "out")
		os.WriteFile(in, b, 0o644)
		os.Remove(out)
		if o, err := exec.Command(zx02, "-f", in, out).CombinedOutput(); err != nil {
			return nil, fmt.Errorf("zx02: %v %s", err, o)
		}
		return os.ReadFile(out)
	}, func() { os.RemoveAll(tmp) }, nil
}

// decompChecks: a compressed 16 KiB write of real source text; corrupted
// streams must be refused or fail the block CRC, never land wrong; and
// protected or overlapping ranges must be refused.
func decompChecks(c *a2mon.Client, zx02, dir string) error {
	comp, done, err := zx02Compressor(zx02)
	if err != nil {
		return err
	}
	defer done()
	data, err := os.ReadFile(filepath.Join(dir, "src-asm.bin"))
	if err != nil {
		return err
	}
	data = data[:min(len(data), scratchLen)]
	r, err := c.CompressedWrite(scratchBase, data, wireRate, 4096, stagingBase, stagingLen, comp)
	if err != nil {
		return err
	}
	if r.RawBlocks != 0 {
		return fmt.Errorf("text should compress: %+v", r)
	}
	z, err := comp(data[:4096])
	if err != nil {
		return err
	}
	rng := mrand.New(mrand.NewSource(7))
	refused, caught := 0, 0
	for i := 0; i < 8; i++ {
		m := append([]byte(nil), z...)
		m[rng.Intn(len(m))] ^= byte(1 << rng.Intn(8))
		if _, err := c.WriteStream(stagingBase, m, wireRate, 0); err != nil {
			return err
		}
		n, crc, err := c.Decomp(stagingBase, len(m), scratchBase, 4096)
		switch {
		case isStatus(err, a2mon.StBadLen):
			refused++
		case err != nil:
			return err
		case n != 4096 || crc != a2mon.CRC16(data[:4096]):
			caught++
		}
	}
	fmt.Printf("malformed streams: %d refused by the decoder, %d caught by length/CRC, %d identical\n", refused, caught, 8-refused-caught)
	dec := func(src uint16, sl int, dst uint16, dl int) error {
		_, _, err := c.Decomp(src, sl, dst, dl)
		return err
	}
	for _, t := range []struct {
		name string
		src  uint16
		sl   int
		dst  uint16
		dl   int
		st   byte
	}{
		{"output over the monitor", stagingBase, len(z), 0x8F00, 0x200, a2mon.StSelf},
		{"output into I/O", stagingBase, len(z), 0xBF00, 0x200, a2mon.StIOProt},
		{"output into zero page", stagingBase, len(z), 0x0100, 0x80, a2mon.StSelf},
		{"input overlaps output", stagingBase, len(z), stagingBase - 0x200, 0x400, a2mon.StSelf},
	} {
		if err := dec(t.src, t.sl, t.dst, t.dl); !isStatus(err, t.st) {
			return fmt.Errorf("%s answered %v", t.name, err)
		}
	}
	return nil
}

func zbench(c *a2mon.Client, zx02, dir string, items []string, block int) ([]zrow, error) {
	if zx02 == "" {
		return nil, errors.New("zbench needs -zx02")
	}
	comp, done, err := zx02Compressor(zx02)
	if err != nil {
		return nil, err
	}
	defer done()
	var rows []zrow
	for _, it := range items {
		data, err := os.ReadFile(filepath.Join(dir, it+".bin"))
		if err != nil {
			return rows, err
		}
		if len(data) > scratchLen {
			data = data[:scratchLen]
		}
		row := zrow{Item: it, Bytes: len(data)}
		t0 := time.Now()
		if _, err := c.WriteStream(scratchBase, data, wireRate, 0); err != nil {
			return rows, fmt.Errorf("%s raw: %w", it, err)
		}
		row.RawSeconds = time.Since(t0).Seconds()
		// Clear the destination so the compressed run proves itself.
		if _, err := c.WriteStream(scratchBase, make([]byte, len(data)), wireRate, 0); err != nil {
			return rows, err
		}
		t0 = time.Now()
		r, err := c.CompressedWrite(scratchBase, data, wireRate, block, stagingBase, stagingLen, comp)
		if err != nil {
			return rows, fmt.Errorf("%s zx02: %w", it, err)
		}
		row.ZSeconds = time.Since(t0).Seconds()
		row.RawRate, row.ZRate = float64(len(data))/row.RawSeconds, float64(len(data))/row.ZSeconds
		row.WireBytes, row.RawBlocks, row.Blocks = r.WireBytes, r.RawBlocks, r.Blocks
		row.DecodeSeconds, row.SendSeconds = r.DecodeTime.Seconds(), r.SendTime.Seconds()
		row.VerifySeconds = (r.Elapsed - r.DecodeTime - r.SendTime).Seconds()
		row.DecodeRetries = r.Retries
		fmt.Printf("%-12s %6d B  raw %7.1f B/s  zx02 %7.1f B/s (%5.1f%% on the wire, %d/%d raw blocks; send %.2fs decode %.2fs verify %.2fs)\n",
			it, len(data), row.RawRate, row.ZRate, 100*float64(r.WireBytes)/float64(len(data)), r.RawBlocks, r.Blocks,
			row.SendSeconds, row.DecodeSeconds, row.VerifySeconds)
		rows = append(rows, row)
	}
	return rows, nil
}

func bench(c *a2mon.Client, count int) ([]benchRow, error) {
	var rows []benchRow
	measure := func(name string, bytesPer int, fn func() error) error {
		h0 := sampleHost(benchIRQ)
		start := time.Now()
		for i := 0; i < count; i++ {
			if err := fn(); err != nil {
				return fmt.Errorf("%s: %w", name, err)
			}
		}
		s := time.Since(start).Seconds()
		r := benchRow{Name: name, Bytes: bytesPer * count, Seconds: s, Rate: float64(bytesPer*count) / s, Host: h0.to(sampleHost(benchIRQ))}
		rows = append(rows, r)
		fmt.Printf("%-24s %8d B %8.3f s %9.1f B/s  host %5.1f%% CPU %6.0f usb irq/s\n", name, r.Bytes, s, r.Rate, r.Host.CPUPercent, r.Host.IRQPerSec)
		return nil
	}
	one := []byte{0x55}
	big := make([]byte, a2mon.MaxPeek)
	for i := range big {
		big[i] = byte(i)
	}
	pattern := func(n, seed int) []byte {
		b := make([]byte, n)
		for i := range b {
			b[i] = byte(i*29 + seed + i>>8)
		}
		return b
	}
	streamWrite := func(n int) func() error {
		reps := 0
		return func() error {
			r, err := c.WriteStream(scratchBase, pattern(n, n), wireRate, 0)
			if reps++; r != nil && (reps == count || err != nil) {
				fmt.Printf("  stream write %d: %s total, %s in %d bursts, %s VERIFY, %d resent, %d bad, %d refused, %d repaired\n",
					n, r.Elapsed.Round(time.Millisecond), r.BurstTime.Round(time.Millisecond), r.Bursts, r.VerifyTime.Round(time.Millisecond),
					r.Resent, r.BadFrames, r.Refused, r.Repaired)
			}
			return err
		}
	}
	steps := []struct {
		name string
		n    int
		fn   func() error
	}{
		{"echo 1 byte", 1, func() error { return echoOnce(c, one) }},
		{"echo 249 per direction", len(big), func() error { return echoOnce(c, big) }},
		{"write 247 (POKE)", 247, func() error { return c.Poke(scratchBase, big[:247], false) }},
		{"read 249 (PEEK)", 249, func() error { _, err := c.Peek(scratchBase, 249, false); return err }},
		{"stream write 247", 247, streamWrite(247)},
		{"stream write 1024", 1024, streamWrite(1024)},
		{"stream write 4096", 4096, streamWrite(4096)},
		{"stream write 16384", 16384, streamWrite(16384)},
		{"stream read 4096", 4096, func() error { _, err := c.ReadStream(0x0800, 4096, false); return err }},
		{"stream read 16384", 16384, func() error { _, err := c.ReadStream(0x0800, 16384, false); return err }},
	}
	for _, s := range steps {
		if err := measure(s.name, s.n, s.fn); err != nil {
			return rows, err
		}
	}
	return rows, nil
}

func hexArg(s string) uint16 {
	n, err := strconv.ParseUint(strings.TrimPrefix(strings.TrimPrefix(s, "$"), "0x"), 16, 16)
	check(err)
	return uint16(n)
}

var cleanups []func()

func atExit(f func()) { cleanups = append(cleanups, f) }

// runCleanups restores adapter settings and releases the lock, newest
// first; fatal and failing reports call it before os.Exit.
func runCleanups() {
	for i := len(cleanups) - 1; i >= 0; i-- {
		cleanups[i]()
	}
	cleanups = nil
}

func defaultLock() string {
	if p := os.Getenv("A2_SERIAL_LOCK"); p != "" {
		return p
	}
	return "build/run/physical-serial.lock"
}

func check(err error) {
	if err != nil {
		fatal(err)
	}
}

func fatal(err error) {
	fmt.Fprintln(os.Stderr, "a2hs:", err)
	runCleanups()
	os.Exit(1)
}

var _ = hex.EncodeToString
