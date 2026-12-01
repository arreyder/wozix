package main

import "os"

// EXPERIMENTAL high-speed SSC cases (firmware/a2mon/hs.inc). They run the
// stock NMOS apple2e with the $9000 HIGHSPEED image and the a2hs host tool.
// A2_SSC_FOLLOW_BAUD=3 retunes MAME's null modem whenever the monitor
// writes the 6551 control register, standing in for the host FTDI. MAME
// clocks control value $10 at XTAL1/16 = 115200; that models the
// documented WDC behaviour and the historical ADTPro use, not proof for
// the physical SY6551 (docs/research/ssc-115200.md).
func init() {
	const entry = "POKE 49338,11:POKE 49339,30:CALL 36864\n"
	image := []string{"A2_NMOS_MONITOR=build/bin/firmware/a2mon-top-hs-s3.bin", "A2_NMOS_ADDRESS=9000", "A2_POST_FRAMES=60", "A2_SSC_FOLLOW_BAUD=3"}
	// A2_ZX02=PATH (the host ZX02 compressor) adds the DECOMP checks.
	zx02 := func(args ...string) []string {
		if p := os.Getenv("A2_ZX02"); p != "" {
			return append([]string{"-zx02", p}, args...)
		}
		return args
	}
	withEnv := func(extra ...string) []string { return append(append([]string(nil), image...), extra...) }
	emuCases = append(emuCases,
		emuCase{Name: "a2mon-native-streams", Frames: 6200, Profile: "live-nmos", Monitor: true, NMOS: true,
			MonCommand: "stream-test", Keys: "POKE 49338,11:POKE 49339,30:CALL 33024\n{w:4800}PRINT 2+2\n",
			Env:       []string{"A2_NMOS_MONITOR=build/bin/firmware/a2mon-ssc-streams-s3.bin", "A2_NMOS_ADDRESS=8100", "A2_NMOS_MAX=3700", "A2_POST_FRAMES=60"},
			Screen:    []string{"PRINT 2+2\n4"},
			MonExpect: []string{"PASS native TCP streams, windows and bounded replay"}},
		// Negotiate 115200, exercise the engine (every byte value, back-to-
		// back escapes, CALL, stream READ, a damaged frame), EXIT at 115200,
		// BASIC at 9600; then a second entry with no host must time out.
		emuCase{Name: "a2mon-hs-115200", Frames: 6000, Profile: "live-nmos", Monitor: true, NMOS: true, MonTool: "a2hs",
			MonArgs: zx02("-rate", "115200", "-count", "64"),
			Env:     withEnv(),
			Keys:    entry + "{w:2700}PRINT 2+2\n{w:120}CALL 36864\n{w:2150}PRINT 6*7\n",
			Screen:  []string{"PRINT 2+2\n4", "PRINT 6*7\n42"},
			MonExpect: []string{"PASS negotiate 115200", "PASS stream READ matches PEEK", "PASS ECHO back-to-back escapes",
				"PASS engine counters", "PASS no host retries", "PASS EXIT acknowledged at the fast rate"}},
		// The same engine at the physically qualified 19200 rate: the first
		// physical stage changes software only, not the line rate.
		emuCase{Name: "a2mon-hs-19200-engine", Frames: 14000, Profile: "live-nmos", Monitor: true, NMOS: true, MonTool: "a2hs",
			MonArgs: zx02("-rate", "19200", "-engine", "-count", "32"),
			Env:     withEnv(),
			Keys:    entry + "{w:9500}PRINT 2+2\n{w:120}CALL 36864\n{w:2150}PRINT 6*7\n",
			Screen:  []string{"PRINT 2+2\n4", "PRINT 6*7\n42"},
			MonExpect: []string{"PASS negotiate 19200", "PASS stream READ matches PEEK", "PASS engine counters",
				"PASS EXIT acknowledged at the fast rate"}},
		// Confirmed at 115200, then silence: the monitor must restore the
		// 9600 registers and return to BASIC by itself (~28.6 s).
		emuCase{Name: "a2mon-hs-watchdog", Frames: 2900, Profile: "live-nmos", Monitor: true, NMOS: true, MonTool: "a2hs",
			MonArgs: []string{"-rate", "115200", "watchdog"},
			Env:     withEnv(),
			Keys:    entry + "{w:2300}PRINT 2+2\n",
			Screen:  []string{"PRINT 2+2\n4"}, MonExpect: []string{"PASS negotiate 115200", "PASS silent after confirmation"}},
		// A request cut off mid-body at 115200, then nothing: the in-frame
		// watchdog must restore 9600 and return to BASIC. (Found on the
		// physical machine: an unbounded watchdog deferral kept it waiting.)
		emuCase{Name: "a2mon-hs-truncate", Frames: 2900, Profile: "live-nmos", Monitor: true, NMOS: true, MonTool: "a2hs",
			MonArgs: []string{"-rate", "115200", "truncate"},
			Env:     withEnv(),
			Keys:    entry + "{w:2300}PRINT 2+2\n",
			Screen:  []string{"PRINT 2+2\n4"}, MonExpect: []string{"PASS negotiate 115200", "PASS truncated frame sent"}},
		// Prepare v2 acknowledged, host never switches: the persistent
		// pending budget (6.6-7.8 s) must roll back to 9600 BASIC.
		emuCase{Name: "a2mon-hs-abandon", Frames: 2000, Profile: "live-nmos", Monitor: true, NMOS: true, MonTool: "a2hs",
			MonArgs: []string{"-rate", "115200", "abandon"},
			Env:     withEnv(),
			Keys:    entry + "{w:1400}PRINT 2+2\n",
			Screen:  []string{"PRINT 2+2\n4"}, MonExpect: []string{"PASS rollback: abandon"}},
	)
	const combinedEntry = "POKE 49338,11:POKE 49339,30:CALL 33024\n"
	combined := []string{"A2_NMOS_MONITOR=build/bin/firmware/a2mon-ssc-net-s3.bin",
		"A2_NMOS_ADDRESS=8100", "A2_NMOS_MAX=3700", "A2_POST_FRAMES=60", "A2_SSC_FOLLOW_BAUD=3"}
	emuCases = append(emuCases,
		emuCase{Name: "a2mon-combined-net", Frames: 6600, Profile: "live-nmos", Monitor: true, NMOS: true,
			Env: combined, Keys: combinedEntry + "{w:3100}PRINT 2+2\n{w:120}CALL 33024\n{w:2150}PRINT 6*7\n",
			Screen:    []string{"PRINT 2+2\n4", "PRINT 6*7\n42"},
			MonExpect: []string{"PASS two concurrent native TCP peers", "PASS bounded IPv4 datagram staging"}},
		emuCase{Name: "a2mon-combined-ssc", Frames: 6200, Profile: "live-nmos", Monitor: true, NMOS: true,
			MonTool: "a2hs", MonArgs: zx02("-rate", "115200", "-count", "64"),
			Env: combined, Keys: combinedEntry + "{w:2900}PRINT 2+2\n{w:120}CALL 33024\n{w:2150}PRINT 6*7\n",
			Screen:    []string{"PRINT 2+2\n4", "PRINT 6*7\n42"},
			MonExpect: []string{"PASS stream WRITE with escaped header checks", "PASS engine counters"}},
		emuCase{Name: "a2mon-combined-coexist", Frames: 1700, Profile: "live-nmos", Monitor: true, NMOS: true,
			MonTool: "a2hs", MonCommand: "coexist", MonArgs: []string{"-rate", "115200"},
			Env: combined, Keys: combinedEntry + "{w:1000}PRINT 2+2\n",
			Screen:    []string{"PRINT 2+2\n4"},
			MonExpect: []string{"PASS interleave TCP, staged IPv4 and streamed WRITE", "PASS EXIT acknowledged at the fast rate"}},
	)
	if addr := os.Getenv("A2_HS_WSTATE_ADDR"); addr != "" {
		emuCases = append(emuCases, emuCase{Name: "a2mon-hs-write-state", Frames: 1800, Profile: "live-nmos", Monitor: true, NMOS: true,
			MonTool: "a2hs", MonCommand: "wstate", MonArgs: []string{"-rate", "115200", "-write-state-addr", addr},
			Env: withEnv(), Keys: entry + "{w:1200}PRINT 2+2\n", Screen: []string{"PRINT 2+2\n4"},
			MonExpect: []string{"PASS entry cleared previous write session", "PASS rate change cleared seeded write-session state"}})
	}
	// Opt-in (A2_HS_RTSGATE=1): RTS-gated idle drawing with MAME's null
	// modem honouring RTS. The physical card routes RTS to host DCD, so the
	// mode is MAME-only; long sessions show sporadic overruns (frames are
	// dropped by CRC and resent) that remain unexplained.
	if os.Getenv("A2_HS_RTSGATE") == "1" {
		emuCases = append(emuCases,
			// Dashboard on and RTS-gated idle drawing with MAME's null modem
			// honouring RTS (A2_SSC_FLOW): fields draw between frames while the
			// host is held off, and the engine still sees no errors.
			emuCase{Name: "a2mon-hs-rtsgate", Frames: 6000, Profile: "live-nmos", Monitor: true, NMOS: true, MonTool: "a2hs",
				MonArgs:   []string{"-rate", "115200", "-top", "-rtsgate", "-count", "64"},
				Env:       withEnv("A2_SSC_FLOW=3:rts"),
				Keys:      entry + "{w:2500}PRINT 2+2\n{w:120}CALL 36864\n{w:2150}PRINT 6*7\n",
				Screen:    []string{"PRINT 2+2\n4", "PRINT 6*7\n42"},
				MonExpect: []string{"PASS negotiate 115200", "PASS engine counters", "PASS EXIT acknowledged at the fast rate"}},
		)
	}
	if os.Getenv("A2_HS_DEBUG") == "1" {
		emuCases = append(emuCases, emuCase{Name: "a2mon-hs-wdebug", Frames: 1500, Profile: "live-nmos", Monitor: true, NMOS: true, MonTool: "a2hs",
			MonArgs: []string{"-v", "-rate", "115200", "wtest"}, Env: withEnv("A2_DEBUG_SSC=2"),
			Keys: entry + "{w:900}PRINT 2+2\n", MonExpect: []string{"PASS stream WRITE"}})
	}
	// Opt-in (A2_HS_PROFILE=1, scripts/profile-hs.sh): trace the fixed
	// a2hs workload between timing marks 1 and 2 for a2prof.
	if os.Getenv("A2_HS_PROFILE") == "1" {
		emuCases = append(emuCases, emuCase{Name: "a2mon-hs-profile", Frames: 1500, Profile: "live-nmos", Monitor: true, NMOS: true, MonTool: "a2hs",
			MonArgs: []string{"-rate", "115200", "profile"},
			Env: withEnv("A2_PROFILE=build/prof/hs/trace", "A2_PROFILE_START=mark:1", "A2_PROFILE_STOP=mark:2", "A2_PROFILE_MEM=none",
				"A2_PROFILE_IO=C0B8:4"),
			Keys:      entry + "{w:900}PRINT 2+2\n",
			Screen:    []string{"PRINT 2+2\n4"},
			MonExpect: []string{"PASS profiled workload", "PASS EXIT acknowledged at the fast rate"}})
	}
}
