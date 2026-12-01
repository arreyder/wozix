package main

import (
	"fmt"
	"strings"

	"apple2-lab/internal/emu"
)

func init() {
	emuCases = append(emuCases,
		netdCase("maux-netd", "netprobe\r{w:1800}ps\r", ""),
		netdCase("maux-netd-mixed", "netprobe >/tmp/netd.log &\r{w:350}ls /bin | sort | wc -l\r{w:1300}ps\r{w:120}cat /tmp/netd.log\r", "ls /bin | sort | wc -l"),
	)
}

func netdCase(name, keys, pipeline string) emuCase {
	return emuCase{
		Name: name, Frames: 4100, Disk: "build/disks/maux-netd.po",
		Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=250"},
		Keys: keys,
		Post: func(r *emu.Result) []string {
			var problems []string
			screen := r.ScreenText()
			for _, text := range []string{
				"IPC: 1024 bytes each way", "TCP: 1024 bytes each way",
				"Dropped packet recovered on poll", "Service death signalled EOF", "NETD RESTART AND FIN OK", "$ ps",
			} {
				if !strings.Contains(screen, text) {
					problems = append(problems, fmt.Sprintf("screen lacks %q", text))
				}
			}
			for _, line := range strings.Split(screen, "\n") {
				if strings.Contains(line, "NETD FAIL") || strings.Contains(line, "netpeer") ||
					strings.HasSuffix(strings.TrimSpace(line), "netd") {
					problems = append(problems, "failed probe or leaked service process: "+strings.TrimSpace(line))
				}
			}
			if pipeline != "" {
				lines := strings.Split(screen, "\n")
				done := false
				for i, line := range lines {
					if !strings.HasSuffix(line, pipeline) || i+1 == len(lines) {
						continue
					}
					var count int
					_, err := fmt.Sscanf(strings.TrimSpace(lines[i+1]), "%d", &count)
					done = err == nil && count > 0
				}
				if !done {
					problems = append(problems, "concurrent shell pipeline failed")
				}
			}
			marks := make(map[int]float64)
			for _, mark := range r.MarksRaw {
				marks[int(mark[0])] = mark[1]
			}
			for _, start := range []int{101, 103} {
				if marks[start] == 0 || marks[start+1] <= marks[start] {
					problems = append(problems, fmt.Sprintf("missing or unordered timing marks %d–%d", start, start+1))
				}
			}
			return problems
		},
	}
}

// Explicit smoke case for the supplemental benchmark's guest application.
func netdTransportSmoke() emuCase {
	return emuCase{
		Name: "maux-netd-transport-smoke", Frames: 3200, Disk: "build/disks/maux-netd-transport.po",
		Env: []string{"A2_CAPS=off", "A2_KEY_DELAY=1200"}, Keys: "netmeasure tcp split 8\r",
		Post: checkTCPMessage("NETMEASURE OK split"),
	}
}
