package main

// Integration cases (docs/integration/gate.md): they run on the integrated
// maux-system.po image, which carries Agent 3's Unix userland, the
// networking programs and the integration benchmarks.

import (
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"

	"apple2-lab/internal/emu"
)

var ipcLine = regexp.MustCompile(`IPC (\w+) n=(\d+) ticks=(\d+) us_per_(\w+)=(\d+)`)

// ipcReport extracts ipcbench lines from the screen, writes them as JSON
// and fails when any wanted measurement is missing. The `phase` order on
// screen (alone, then with competing load) is preserved.
func ipcReport(name string, want []string) func(*emu.Result) []string {
	return func(r *emu.Result) []string {
		type row struct {
			Test      string `json:"test"`
			N         int    `json:"n"`
			Ticks     int    `json:"ticks"`
			Unit      string `json:"unit"`
			USPerUnit int    `json:"us_per_unit"`
		}
		var rows []row
		for _, m := range ipcLine.FindAllStringSubmatch(r.ScreenText(), -1) {
			n, _ := strconv.Atoi(m[2])
			t, _ := strconv.Atoi(m[3])
			u, _ := strconv.Atoi(m[5])
			rows = append(rows, row{m[1], n, t, m[4], u})
		}
		_ = os.MkdirAll("build/reports", 0o755)
		b, _ := json.MarshalIndent(rows, "", "  ")
		_ = os.WriteFile(filepath.Join("build/reports", name+".json"), b, 0o644)
		var bad []string
		txt := r.ScreenText()
		for _, w := range want {
			if !strings.Contains(txt, "IPC "+w+" ") {
				bad = append(bad, fmt.Sprintf("no %q measurement on screen", w))
			}
		}
		return bad
	}
}

const ipcKeys = "ipcbench pingpong 120\r{w:1500}ipcbench bulk 8\r{w:2400}ipcbench pool 32\r{w:900}" +
	"ipcbench spin 120 &\r{w:200}ipcbench pingpong 30\r{w:2400}ipcbench bulk 4\r{w:3000}echo IPC-DONE\r"

func init() {
	emuCases = append(emuCases,
		// Same measurement on the scheduler experiment image (draft one-
		// head-insertion-per-tick wakeup; docs/integration/netd-evaluation.md).
		// Built by hand from third_party/src/maux-boost; not part of the gate.
		emuCase{Name: "integ-ipc-boost", Frames: 16000, Disk: "build/disks/maux-system-boost.po",
			Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=600"},
			Keys: ipcKeys,
			Post: ipcReport("integ-ipc-boost", []string{"pingpong", "pipebulk", "poolwrite", "poolread"})},
		// Acceptance demonstration (emulator): enhanced shell, a concurrent
		// background pipeline and an HTTPS download through the gateway
		// while top samples, then cleanup. Native in-maux TCP/IP is not
		// available yet (docs/integration/status.md); networking here is the
		// offloaded gateway backend.
		emuCase{Name: "integ-demo", Frames: 32000, Disk: "build/disks/maux-system.po", NetGW: true,
			Env: []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=5000", "A2_SSC_IRQ=on"},
			Keys: "msh\r{w:600}seq 1 3000 | awk '{s+=$1} END {print s}' > /tmp/sum &\r{w:900}" +
				"seq 1 2000 | sort | uniq | wc -l > /tmp/cnt &\r{w:900}lnget -o /tmp/big @HTTPS@/big &\r{w:900}" +
				"top -b -n 2 -d 2\r{w:3600}wait\r{w:3000}echo SUM $(cat /tmp/sum) CNT $(cat /tmp/cnt)\r{w:600}" +
				"ps\r{w:600}free\r",
			Speed: 4,
			Post: func(r *emu.Result) []string {
				txt := r.ScreenText()
				var bad []string
				for _, w := range []string{"PID", "ProcBanks", "Pipes 0/8 active", "OFT 0/16 open"} {
					if !strings.Contains(txt, w) {
						bad = append(bad, "screen lacks "+w)
					}
				}
				for _, want := range []string{"SUM 4501500", "CNT 2000"} {
					if !strings.Contains(strings.Join(strings.Fields(txt), " "), want) {
						bad = append(bad, "pipeline result: screen lacks "+want)
					}
				}
				return append(bad, checkNetFiles(r, map[string][]byte{"TMP/BIG": netgwBig})...)
			}},
		// Concurrent open files beyond the resident MLI I/O buffers:
		// one process with 5 files, then three at once with 4 each (15 open incl. redirections, of
		// OFT_COUNT 16), every byte verified (docs/integration/kernel-memory.md).
		emuCase{Name: "integ-files", Frames: 24000, Disk: "build/disks/maux-system.po",
			Env: []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=600"},
			Keys: "filestress 5 4\r{w:3000}filestress 4 2 >/tmp/s1 &\r{w:120}filestress 4 2 >/tmp/s2 &\r{w:120}" +
				"filestress 4 2 >/tmp/s3 &\r{w:600}wait\r{w:200}cat /tmp/s1 /tmp/s2 /tmp/s3\r",
			Post: func(r *emu.Result) []string {
				if n := strings.Count(r.ScreenText(), "FILESTRESS OK"); n != 4 {
					return []string{fmt.Sprintf("FILESTRESS OK %d times, want 4", n)}
				}
				if strings.Contains(r.ScreenText(), "FILESTRESS FAIL") {
					return []string{"FILESTRESS FAIL on screen"}
				}
				return nil
			}},
		// SYS_POLL (maux 0010): timeout, readiness, wake, selective mask,
		// EOF, error cases and a byte-exact ping-pong through poll.
		emuCase{Name: "integ-poll", Frames: 4200, Disk: "build/disks/maux-system.po",
			Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=300"},
			Keys: "polltest\r",
			Post: func(r *emu.Result) []string {
				if !strings.Contains(r.ScreenText(), "POLLTEST OK") {
					return []string{"screen lacks POLLTEST OK"}
				}
				return nil
			}},
		// SYS_POLL under concurrency: two blocking pollers woken only by
		// their own pipes, simultaneous readiness, idle poller costs no
		// CPU, 4 KiB stream under CPU load with no lost wakeup.
		emuCase{Name: "integ-pollstress", Frames: 6000, Disk: "build/disks/maux-system.po",
			Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=300"},
			Keys: "pollstress\r",
			Post: func(r *emu.Result) []string {
				if !strings.Contains(r.ScreenText(), "PSTRESS OK") {
					return []string{"screen lacks PSTRESS OK"}
				}
				return nil
			}},
		// Interprocess and cross-bank costs that decide where native
		// networking can live (docs/integration/netd-evaluation.md).
		// Second half repeats the pipe tests with a CPU-bound process.
		emuCase{Name: "integ-ipc", Frames: 16000, Disk: "build/disks/maux-system.po",
			Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=600"},
			Keys: ipcKeys,
			Post: ipcReport("integ-ipc", []string{"pingpong", "pipebulk", "poolwrite", "poolread"})},
	)
}
