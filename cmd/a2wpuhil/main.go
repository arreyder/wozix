// Command a2wpuhil is the host bridge of the MAME <-> RP2350 HIL path
// (A2-2008, plan docs/architecture/mame-rp2350-hil-bridge.md). It owns the
// CDC device exclusively, emulates the WPU v0.1 slot register file, and serves
// the MAME Lua tap (emulator/mame/wpuhil.lua) over a FIFO pair and/or a UNIX
// socket in one directory that is the only thing bind-mounted into Docker.
//
//	a2wpuhil -dir <shared-dir> -device /dev/ttyACM0 [-lock F] [-sock] [-trace F]
//	a2wpuhil -dir <shared-dir> -device /dev/pts/N -allow-pty   # host_cdc_daemon twin
//	a2wpuhil --mock -replay builtin|corpus.json                # A2-2221 CI replay, no device
//	a2wpuhil --mock -dir <shared-dir> [-sock]                  # in-process mock bridge
package main

import (
	"flag"
	"fmt"
	"io"
	"os"
	"os/signal"
	"path/filepath"
	"syscall"
	"time"

	"apple2-lab/internal/wpuhil"
)

func main() {
	dir := flag.String("dir", "", "shared directory for req.fifo/rsp.fifo (and wpuhil.sock)")
	dev := flag.String("device", "", "CDC device (/dev/ttyACM*), or /dev/pts/N with -allow-pty")
	lock := flag.String("lock", "", "extra exclusive lock file")
	allowPTY := flag.Bool("allow-pty", false, "accept a pseudo-terminal backend (host twin)")
	sock := flag.Bool("sock", false, "also serve <dir>/wpuhil.sock")
	trace := flag.String("trace", "", "write every register access to this file")
	timeout := flag.Duration("timeout", 250*time.Millisecond, "per-frame response budget")
	mock := flag.Bool("mock", false, "in-process mock backend (CI; never opens a device)")
	replayPath := flag.String("replay", "", "replay corpus JSON file (or 'builtin') through the bridge and exit")
	fastReplay := flag.String("fast-replay", "", "replay a fast data-plane mailbox/FIFO corpus JSON and exit")
	flag.Parse()
	if *mock && *dev != "" {
		fmt.Fprintln(os.Stderr, "a2wpuhil: -mock and -device are mutually exclusive")
		os.Exit(2)
	}
	if *replayPath != "" && *fastReplay != "" {
		fmt.Fprintln(os.Stderr, "a2wpuhil: -replay and -fast-replay are mutually exclusive")
		os.Exit(2)
	}
	if (*replayPath != "" || *fastReplay != "") && !*mock && *dev == "" {
		fmt.Fprintln(os.Stderr, "a2wpuhil: -replay/-fast-replay needs -mock (CI) or an explicit -device")
		os.Exit(2)
	}
	if !*mock && (*dir == "" || *dev == "") && *replayPath == "" && *fastReplay == "" {
		flag.Usage()
		os.Exit(2)
	}
	if *mock && *dir == "" && *replayPath == "" && *fastReplay == "" {
		fmt.Fprintln(os.Stderr, "a2wpuhil: -mock serving needs -dir (or use -replay/-fast-replay)")
		os.Exit(2)
	}
	var be wpuhil.Backend
	if *mock {
		be = wpuhil.NewMockBackend()
	} else {
		var err error
		be, err = wpuhil.OpenDevice(*dev, wpuhil.DeviceOpts{LockPath: *lock, AllowPTY: *allowPTY})
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
	}
	defer be.Close()
	id, err := wpuhil.Identify(be, 2*time.Second)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	fmt.Printf("IDENT board=%04x abi=%04x caps=%08x slot=%d\n", id.BoardID, id.ABI, id.Caps, id.Slot)
	rf := wpuhil.NewRegFile(be, id.ABI, *timeout)
	if *trace != "" {
		tf, err := os.Create(*trace)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		defer tf.Close()
		rf.Log = tf
	}
	if *fastReplay != "" {
		if err := runFastReplay(*fastReplay, be, *timeout, rf.Log, os.Stdout); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		return
	}
	if *replayPath != "" {
		var corpus wpuhil.ReplayCorpus
		if *replayPath == "builtin" {
			corpus, err = wpuhil.DefaultCorpus()
		} else {
			var b []byte
			b, err = os.ReadFile(*replayPath)
			if err == nil {
				corpus, err = wpuhil.LoadCorpus(b)
			}
		}
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		rep := wpuhil.Replay(rf, corpus)
		for _, s := range rep.Steps {
			verdict := "PASS"
			if !s.Pass {
				verdict = "FAIL"
			}
			fmt.Printf("STEP %s %s %s elapsed_ms=%d\n", s.Name, verdict, s.Detail, s.Duration.Milliseconds())
		}
		fmt.Printf("REPLAY corpus=%s steps=%d pass=%d fail=%d elapsed_ms=%d transacts=%d\n",
			rep.Corpus, len(rep.Steps), rep.Passed, rep.Failed, rep.Elapsed.Milliseconds(), rep.Transacts)
		if !rep.OK() {
			fmt.Println("RESULT FAIL")
			os.Exit(1)
		}
		fmt.Println("RESULT PASS")
		return
	}
	if err := wpuhil.MakeFifos(*dir); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	rq, rs := wpuhil.FifoPaths(*dir)
	defer os.Remove(rq)
	defer os.Remove(rs)
	stop := make(chan struct{})
	errc := make(chan error, 2)
	go func() { errc <- wpuhil.ServeFifos(rf, *dir, stop) }()
	if *sock {
		go func() { errc <- wpuhil.ServeUnix(rf, filepath.Join(*dir, "wpuhil.sock"), stop) }()
	}
	fmt.Println("READY")
	sig := make(chan os.Signal, 1)
	signal.Notify(sig, syscall.SIGINT, syscall.SIGTERM)
	select {
	case <-sig:
	case err = <-errc:
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
		}
	}
	close(stop)
	c := rf.C
	fmt.Printf("STATS reads=%d writes=%d forwarded=%d refused=%d malformed=%d timeouts=%d io=%d rx_underflow=%d tx_overflow=%d resets=%d\n",
		c.Reads, c.Writes, c.FramesForwarded, c.FramesRefused, c.FramesMalformedLocal,
		c.Timeouts, c.IOErrors, c.RXUnderflow, c.TXOverflow, c.SoftResets)
}

// runFastReplay drives one fast data-plane mailbox/FIFO corpus through the
// same Backend the framed bridge uses (mock or existing firmware over PTY/CDC).
func runFastReplay(path string, be wpuhil.Backend, timeout time.Duration, log io.Writer, out io.Writer) error {
	b, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	c, err := wpuhil.LoadFastCorpus(b)
	if err != nil {
		return err
	}
	fp := wpuhil.NewFastPlane(be, timeout)
	fp.Log = log
	rep := wpuhil.ReplayFast(fp, c)
	for _, s := range rep.Steps {
		verdict := "PASS"
		if !s.Pass {
			verdict = "FAIL"
		}
		fmt.Fprintf(out, "FASTSTEP %s %s %s elapsed_ms=%d\n", s.Name, verdict, s.Detail, s.Duration.Milliseconds())
	}
	fmt.Fprintf(out, "FASTREPLAY corpus=%s steps=%d pass=%d fail=%d elapsed_ms=%d loads=%d unloads=%d execs=%d frames=%d reg_writes=%d reg_reads=%d fifo_in=%d fifo_out=%d\n",
		rep.Corpus, len(rep.Steps), rep.Passed, rep.Failed, rep.Elapsed.Milliseconds(),
		rep.C.Loads, rep.C.Unloads, rep.C.Execs, rep.C.Frames, rep.C.RegWrites, rep.C.RegReads,
		rep.C.FifoInBytes, rep.C.FifoOutBytes)
	if !rep.OK() {
		fmt.Fprintln(out, "RESULT FAIL")
		return fmt.Errorf("wpuhil: fast replay failed (%d/%d steps)", rep.Failed, len(rep.Steps))
	}
	fmt.Fprintln(out, "RESULT PASS")
	return nil
}
