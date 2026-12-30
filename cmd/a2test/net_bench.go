package main

import (
	"bytes"
	"context"
	"crypto/sha256"
	"fmt"
	"io"
	"math"
	"net"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"sync"
	"time"

	"apple2-lab/internal/emu"
	"apple2-lab/internal/netgw"
	"apple2-lab/internal/prodos"
)

const (
	benchUpload = iota
	benchDownload
	benchDuplex
	benchPing
)

type netWorkload struct {
	name    string
	mode    int
	size    int
	clients int
	rounds  int
	load    string
	slow    bool
	drop    bool
	frames  int
}

var netWorkloads = []netWorkload{
	{name: "idle", frames: 2250},
	{name: "upload", mode: benchUpload, size: 384, clients: 1, frames: 4800},
	{name: "download", mode: benchDownload, size: 384, clients: 1, frames: 5400},
	{name: "duplex", mode: benchDuplex, size: 384, clients: 1, frames: 5400},
	{name: "parallel", mode: benchDuplex, size: 384, clients: 2, frames: 7200},
	{name: "cpu", mode: benchDuplex, size: 384, clients: 1, load: "c", frames: 5400},
	{name: "disk-read", mode: benchDuplex, size: 384, clients: 1, load: "r", frames: 5400},
	{name: "disk-write", mode: benchDuplex, size: 384, clients: 1, load: "w", frames: 5400},
	{name: "ram-sort", mode: benchDuplex, size: 384, clients: 1, load: "b", frames: 6800},
	{name: "disk-sort", mode: benchDuplex, size: 384, clients: 1, load: "t", frames: 6800},
	{name: "interactive", mode: benchPing, size: 12, clients: 1, frames: 4800},
}

var netSoakWorkloads = []netWorkload{
	{name: "sustained", mode: benchDuplex, size: 3072, clients: 1, slow: true, frames: 22000},
	{name: "eight", mode: benchDuplex, size: 256, clients: 8, slow: true, frames: 33000},
	{name: "churn", mode: benchDuplex, size: 32, clients: 1, rounds: 24, frames: 16500},
	{name: "reply-loss", mode: benchDuplex, size: 128, clients: 1, drop: true, frames: 4800},
	{name: "mixed-soak", mode: benchDuplex, size: 1024, clients: 2, slow: true, load: "ct", frames: 18000},
}

type distribution struct {
	Count  int     `json:"count"`
	Median float64 `json:"median"`
	P95    float64 `json:"p95"`
	P99    float64 `json:"p99"`
	Max    float64 `json:"max"`
}

func percentileSummary(values []float64) distribution {
	if len(values) == 0 {
		return distribution{}
	}
	values = slices.Clone(values)
	slices.Sort(values)
	at := func(q float64) float64 { return values[int(math.Ceil(q*float64(len(values))))-1] }
	return distribution{len(values), at(.5), at(.95), at(.99), at(1)}
}

type netBenchStream struct {
	Index         int `json:"index"`
	Sent          int `json:"sent"`
	Received      int `json:"received"`
	Ticks         int `json:"ticks"`
	Frames        int `json:"frames"`
	SSCInterrupts int `json:"ssc_interrupts_cumulative"`
	SSCOverruns   int `json:"ssc_overruns_cumulative"`
	SSCDrops      int `json:"ssc_drops_cumulative"`
}

type netBenchResult struct {
	check
	Capture            string           `json:"capture"`
	WallSeconds        float64          `json:"host_capture_seconds"`
	EmuSeconds         float64          `json:"guest_transfer_seconds,omitempty"`
	EmuCycles          uint64           `json:"guest_transfer_cycles,omitempty"`
	SentPerSecond      float64          `json:"tx_payload_bytes_per_guest_second,omitempty"`
	ReceivedPerSecond  float64          `json:"rx_payload_bytes_per_guest_second,omitempty"`
	CyclesPerByte      float64          `json:"elapsed_guest_cycles_per_payload_byte,omitempty"`
	PayloadSHA256      string           `json:"expected_sha256_per_direction,omitempty"`
	SchedulerMs        distribution     `json:"sleep_to_return_guest_ms"`
	SchedulerTicks     distribution     `json:"sleep_to_return_ticks"`
	InteractiveMs      distribution     `json:"request_response_guest_ms"`
	LoadOverlapSeconds float64          `json:"load_overlap_guest_seconds,omitempty"`
	CPUOverlapSeconds  float64          `json:"cpu_load_overlap_guest_seconds,omitempty"`
	PoolFreeBanks      int              `json:"pool_free_banks_after_reap,omitempty"`
	Fairness           float64          `json:"stream_goodput_jain_index,omitempty"`
	PeerWallSeconds    distribution     `json:"peer_connection_host_seconds"`
	Gateway            netgw.Stats      `json:"gateway"`
	Streams            []netBenchStream `json:"streams,omitempty"`
}

type netBenchReport struct {
	Emulator string           `json:"emulator"`
	CPU      string           `json:"cpu"`
	CPUHz    int              `json:"cpu_hz"`
	Baud     int              `json:"baud"`
	Speed    int              `json:"emulator_speed"`
	Window   int              `json:"serial_reply_credit_window"`
	Binary   int64            `json:"native_benchmark_binary_bytes"`
	Kernel   uint32           `json:"flat_maux_kernel_bytes"`
	DiskHash string           `json:"play_image_sha256"`
	Time     time.Time        `json:"time"`
	Results  []netBenchResult `json:"results"`
	Soak     []emuCaseResult  `json:"soak_lifecycle,omitempty"`
}

func runNetBench(path string, jobs, repeat int, only string, soak bool, window int, disk string) int {
	if jobs < 1 || repeat < 1 || window < 1 || window > 8 {
		fmt.Fprintln(os.Stderr, "netbench: -j and -repeat must be positive and -window must be in 1..8")
		return 2
	}
	if !emu.ROMsInstalled(root) {
		fmt.Fprintln(os.Stderr, emu.ErrNoROMs)
		return 3
	}
	if path == "" {
		path = p("build", "reports", "netbench.json")
	}
	if err := prepareNetROM(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	work := netWorkloads
	if soak {
		work = slices.Concat(netWorkloads, netSoakWorkloads)
	}
	var selected []netWorkload
	if only == "" {
		selected = work
	} else {
		for _, name := range strings.Split(only, ",") {
			i := slices.IndexFunc(work, func(w netWorkload) bool { return w.name == name })
			if i < 0 || slices.Contains(selected, work[i]) {
				fmt.Fprintln(os.Stderr, "netbench: unknown or duplicate workload", name)
				return 2
			}
			selected = append(selected, work[i])
		}
	}
	if os.Getenv("A2_NET_PROFILE") != "" && (len(selected) != 1 || repeat != 1) {
		fmt.Fprintln(os.Stderr, "netbench: select one workload and capture when profiling")
		return 2
	}
	stamp := time.Now().UTC()
	if err := os.MkdirAll(p("build", "emu"), 0o755); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	base, err := os.MkdirTemp(p("build", "emu"), "netbench-")
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	rep := netBenchReport{Emulator: "MAME 0.285 apple2ee", CPU: "MAME W65C02", CPUHz: 1021800, Baud: 9600,
		Speed: 4, Window: window, Time: stamp, Results: make([]netBenchResult, len(selected)*repeat)}
	if err := rep.readImage(disk); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	var wg sync.WaitGroup
	slots := make(chan struct{}, jobs)
	for i, w := range selected {
		for n := range repeat {
			slots <- struct{}{}
			wg.Go(func() {
				defer func() { <-slots }()
				dir := filepath.Join(base, fmt.Sprintf("%s-%d", w.name, n+1))
				result := captureNetBench(w, dir, rep.Speed, rep.Window, disk)
				rep.Results[i*repeat+n] = result
				fmt.Printf("%-5s %s #%d %s\n", strings.ToUpper(result.Status), w.name, n+1, result.Detail)
			})
		}
	}
	wg.Wait()
	code := 0
	for _, result := range rep.Results {
		if !result.Pass {
			code = 1
		}
	}
	if soak && only == "" {
		for n := range repeat {
			for _, c := range emuCases {
				if c.TCPGW == "life" || c.TCPGW == "restart" || c.TCPGW == "scale" {
					c.Disk = disk
					result := runCaseAt(c, nil, filepath.Join(base, fmt.Sprintf("%s-%d", c.Name, n+1)))
					rep.Soak = append(rep.Soak, result)
					fmt.Printf("%-5s %s %s\n", strings.ToUpper(result.Status), c.Name, result.Detail)
					if !result.Pass {
						code = 1
					}
				}
			}
		}
	}
	writeJSON(path, rep)
	return code
}

func (rep *netBenchReport) readImage(path string) error {
	data, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	img := &prodos.Image{Data: data}
	entries, err := img.Walk()
	if err != nil {
		return err
	}
	for _, e := range entries {
		switch e.Path {
		case "BIN/LNTPERF":
			rep.Binary = int64(e.EOF)
		case "MAUX.SYSTEM":
			rep.Kernel = e.EOF
		}
	}
	if rep.Binary == 0 || rep.Kernel == 0 {
		return fmt.Errorf("%s: missing MAUX.SYSTEM or BIN/LNTPERF (make disks)", path)
	}
	rep.DiskHash = fmt.Sprintf("%x", sha256.Sum256(data))
	return nil
}

type netBenchPeer struct {
	hash [sha256.Size]byte
	time float64
	err  error
}

// Drop the first body byte of the OPEN reply after HELLO. The gateway has
// already opened the connection, so the client must replay the same request.
type lostOpenReply struct {
	net.Conn
	flags   int
	dropped bool
}

func (link *lostOpenReply) Write(b []byte) (int, error) {
	if len(b) == 1 {
		if b[0] == netgw.FlagByte {
			link.flags++
		} else if link.flags == 3 && !link.dropped {
			link.dropped = true
			return 1, nil
		}
	}
	return link.Conn.Write(b)
}

func netBenchPayload(n int) []byte {
	b := make([]byte, n)
	for i := range b {
		b[i] = byte(i*73 + (i>>8)*17 + 19)
	}
	return b
}

func benchmarkPeer(c *net.TCPConn, w netWorkload, payload []byte) (result netBenchPeer) {
	begin := time.Now()
	defer func() { result.time = time.Since(begin).Seconds() }()
	h := sha256.New()
	if w.mode == benchDownload {
		if _, err := c.Write(payload); err != nil {
			result.err = err
			return
		}
		if err := c.CloseWrite(); err != nil {
			result.err = err
			return
		}
	}
	buf := make([]byte, 4096)
	if w.slow {
		buf = buf[:47]
	}
	for {
		n, err := c.Read(buf)
		if n > 0 {
			h.Write(buf[:n])
			if w.mode == benchDuplex || w.mode == benchPing {
				if w.slow {
					time.Sleep(4 * time.Millisecond)
				}
				if _, err := c.Write(buf[:n]); err != nil {
					result.err = err
					return
				}
			}
		}
		if err != nil {
			if err != io.EOF {
				result.err = err
			}
			break
		}
	}
	copy(result.hash[:], h.Sum(nil))
	return
}

func captureNetBench(w netWorkload, dir string, speed, window int, disk string) (res netBenchResult) {
	w.rounds = max(1, w.rounds)
	res.check = check{Name: w.name, Status: "fail"}
	res.Capture = dir
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Minute)
	defer cancel()
	opts := emu.Options{Root: root, Image: disk, OutDir: dir,
		Speed: speed, Frames: w.frames, Env: []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=400"}}
	if err := configureNetProfile(&opts); err != nil {
		res.Detail = err.Error()
		return
	}
	var g *netgw.Gateway
	var peers chan netBenchPeer
	payload := netBenchPayload(w.size)
	if w.clients == 0 {
		opts.Keys = "lntperf probe >/tmp/ticks\r"
	} else {
		peers = make(chan netBenchPeer, w.clients*w.rounds)
		ready := make(chan struct{})
		var mu sync.Mutex
		var accepted int
		peer, err := tcpListen(func(c *net.TCPConn) {
			deadline, _ := ctx.Deadline()
			c.SetDeadline(deadline)
			mu.Lock()
			accepted++
			if accepted == w.clients {
				close(ready)
			}
			mu.Unlock()
			select {
			case <-ready:
			case <-ctx.Done():
				return
			}
			r := benchmarkPeer(c, w, payload)
			select {
			case peers <- r:
			case <-ctx.Done():
			}
		})
		if err != nil {
			res.Detail = err.Error()
			return
		}
		defer peer.Close()
		serial, err := net.Listen("tcp4", "127.0.0.1:0")
		if err != nil {
			res.Detail = err.Error()
			return
		}
		defer serial.Close()
		g = netgw.New(netgw.Config{Policy: netgw.Policy{Allow: []netgw.Rule{tcpRule(peer)}}, BufSize: 256, OutSize: 128})
		defer g.Close()
		go func() {
			if c, err := serial.Accept(); err == nil {
				stop := context.AfterFunc(ctx, func() { c.Close() })
				defer stop()
				if w.drop {
					g.Serve(&lostOpenReply{Conn: c})
				} else {
					g.Serve(c)
				}
			}
		}()
		useSerialFixture(&opts, serial)
		opts.Env = append(opts.Env, "A2_SSC_IRQ=on")
		opts.Keys = "lntperf probe 5 >/tmp/ticks &\r{w:0}"
		opts.Keys += fmt.Sprintf("lntperf %d %d %d %d %d %d", w.mode, peer.Addr().(*net.TCPAddr).Port, w.size, w.clients, window, w.rounds)
		if w.load != "" {
			opts.Keys += " " + w.load
		}
		opts.Keys += " >/tmp/perf\r"
	}
	begin := time.Now()
	r, err := emu.Run(ctx, opts)
	res.WallSeconds = time.Since(begin).Seconds()
	if err != nil {
		res.Detail = err.Error()
		return
	}
	files, err := netBenchFiles(filepath.Join(dir, "disk.hdv"))
	if err != nil {
		res.Detail = err.Error()
		return
	}
	bad := res.recordProbe(r, files["TMP/TICKS"])
	if g != nil {
		res.Gateway = g.Stats()
		bad = append(bad, res.recordStreamResults(w, r, files, payload, peers)...)
	}
	res.Pass = len(bad) == 0
	if res.Pass {
		res.Status = "pass"
	}
	res.Detail = strings.Join(bad, "; ")
	return
}

func netBenchFiles(path string) (map[string][]byte, error) {
	disk, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	img := prodos.Image{Data: disk}
	entries, err := img.Walk()
	if err != nil {
		return nil, err
	}
	want := []string{"TMP/TICKS", "TMP/PERF", "TMP/LOAD", "TMP/PERFOUT"}
	out := make(map[string][]byte)
	for _, e := range entries {
		if slices.Contains(want, e.Path) {
			out[e.Path], err = img.ReadFile(e)
			if err != nil {
				return nil, err
			}
		}
	}
	return out, nil
}

func markDurations(r *emu.Result, start, end byte) []float64 {
	var out []float64
	var from float64
	for _, m := range r.Marks() {
		if m.Value == start && from == 0 {
			from = m.T
		} else if m.Value == end && from > 0 && from < m.T {
			out = append(out, m.T-from)
			from = 0
		}
	}
	return out
}

func inMillis(seconds []float64) distribution {
	for i := range seconds {
		seconds[i] *= 1000
	}
	return percentileSummary(seconds)
}

func (res *netBenchResult) recordProbe(r *emu.Result, file []byte) []string {
	text, _ := mauxText(file)
	var ticks []float64
	for _, field := range strings.Fields(text) {
		n, err := strconv.Atoi(field)
		if err != nil || n < 1 {
			return []string{"invalid guest scheduler sample: " + field}
		}
		ticks = append(ticks, float64(n))
	}
	res.SchedulerTicks = percentileSummary(ticks)
	res.SchedulerMs = inMillis(markDurations(r, 205, 206))
	if res.SchedulerTicks.Count != 300 || res.SchedulerMs.Count != 300 {
		return []string{fmt.Sprintf("want 300 scheduler samples, got %d tick and %d clock samples", res.SchedulerTicks.Count, res.SchedulerMs.Count)}
	}
	return nil
}

func (res *netBenchResult) recordStreamResults(w netWorkload, r *emu.Result, files map[string][]byte, payload []byte, peers chan netBenchPeer) []string {
	var bad []string
	var tx, rx int
	if w.mode != benchDownload {
		tx = w.size
	}
	if w.mode != benchUpload {
		rx = w.size
	}
	digest := sha256.Sum256(payload)
	res.PayloadSHA256 = fmt.Sprintf("%x", digest)
	if tx == 0 {
		digest = sha256.Sum256(nil)
	}
	var wall []float64
	sessions := w.clients * w.rounds
	for range sessions {
		select {
		case peer := <-peers:
			wall = append(wall, peer.time)
			if peer.err != nil || peer.hash != digest {
				bad = append(bad, fmt.Sprintf("peer checksum %x, want %x, error %v", peer.hash, digest, peer.err))
			}
		default:
			bad = append(bad, "TCP peer did not complete before capture")
		}
	}
	res.PeerWallSeconds = percentileSummary(wall)
	text, _ := mauxText(files["TMP/PERF"])
	var done bool
	for _, line := range strings.Split(strings.TrimSpace(text), "\n") {
		if strings.HasPrefix(line, "done ") {
			var before, after int
			_, err := fmt.Sscanf(line, "done %d %d", &before, &after)
			done = err == nil && before == after && after > 0
			res.PoolFreeBanks = after
			continue
		}
		var s netBenchStream
		_, err := fmt.Sscanf(line, "stream %d %d %d %d %d %d %d %d", &s.Index, &s.Sent, &s.Received,
			&s.Ticks, &s.Frames, &s.SSCInterrupts, &s.SSCOverruns, &s.SSCDrops)
		if err != nil || s.Sent != tx || s.Received != rx || s.SSCOverruns != 0 || s.SSCDrops != 0 {
			bad = append(bad, "unexpected guest stream result: "+line)
		} else {
			res.Streams = append(res.Streams, s)
		}
	}
	if !done {
		bad = append(bad, "guest did not reap every workload and restore the RAMWorks pool")
	}
	slices.SortFunc(res.Streams, func(a, b netBenchStream) int { return a.Index - b.Index })
	if len(res.Streams) != sessions {
		bad = append(bad, fmt.Sprintf("want %d guest streams, got %d", sessions, len(res.Streams)))
	}
	var rates, squares float64
	for i, s := range res.Streams {
		if s.Index != i {
			bad = append(bad, "missing or duplicate guest stream index")
			break
		}
		if s.Ticks > 0 {
			rate := float64(s.Sent+s.Received) / float64(s.Ticks)
			rates, squares = rates+rate, squares+rate*rate
		}
	}
	if w.clients > 1 && w.rounds == 1 && squares > 0 {
		res.Fairness = rates * rates / (float64(w.clients) * squares)
	}
	if s := res.Gateway; s.Active != 0 || s.Opens != uint64(sessions) || s.BytesFromApple != uint64(tx*sessions) ||
		s.BytesToApple != uint64(rx*sessions) || s.MaxActive != w.clients || s.IdleClosed != 0 {
		bad = append(bad, fmt.Sprintf("unexpected gateway counters: %+v", s))
	}
	if w.drop && res.Gateway.Replays != 1 {
		bad = append(bad, "missing exact replay after the injected reply loss")
	}
	if elapsed := markDurations(r, 201, 202); len(elapsed) == 1 {
		res.EmuSeconds = elapsed[0]
		res.EmuCycles = uint64(math.Round(elapsed[0] * r.CPUClock))
		res.SentPerSecond, res.ReceivedPerSecond = float64(tx*sessions)/elapsed[0], float64(rx*sessions)/elapsed[0]
		res.CyclesPerByte = float64(res.EmuCycles) / float64((tx+rx)*sessions)
	} else {
		bad = append(bad, "missing or duplicate guest start/finish marks")
	}
	if w.mode == benchPing {
		res.InteractiveMs = inMillis(markDurations(r, 203, 204))
		if res.InteractiveMs.Count != w.size {
			bad = append(bad, "missing round-trip marks")
		}
	}
	if strings.ContainsAny(w.load, "crw") {
		if load, _ := mauxText(files["TMP/LOAD"]); !strings.HasPrefix(load, "load ") {
			bad = append(bad, "background load did not finish")
		}
	}
	if strings.ContainsAny(w.load, "rwbt") {
		res.LoadOverlapSeconds = loadOverlap(r, res.EmuSeconds, 207, 208)
		if res.LoadOverlapSeconds <= 0 {
			bad = append(bad, "background load did not overlap the transfer")
		}
	}
	if strings.ContainsRune(w.load, 'c') {
		res.CPUOverlapSeconds = loadOverlap(r, res.EmuSeconds, 209, 210)
		if res.CPUOverlapSeconds <= 0 {
			bad = append(bad, "CPU load did not overlap the transfer")
		}
	}
	if w.load == "w" && !bytes.Equal(files["TMP/PERFOUT"], bytes.Repeat([]byte{'X'}, 128<<10)) {
		bad = append(bad, "sequential write output differs")
	}
	if strings.ContainsAny(w.load, "bt") {
		storage := "the data pool"
		if strings.ContainsRune(w.load, 't') {
			storage = "a temp file"
		}
		bad = append(bad, checkSortStorage(r, storage)...)
	}
	return bad
}

func loadOverlap(r *emu.Result, elapsed float64, beginMark, endMark byte) float64 {
	var transfer, start float64
	for _, m := range r.Marks() {
		if m.Value == 201 && transfer == 0 {
			transfer = m.T
		}
		if m.Value == beginMark && start == 0 {
			start = m.T
		}
		if m.Value == endMark && transfer > 0 && start > 0 {
			return math.Max(0, math.Min(m.T, transfer+elapsed)-math.Max(start, transfer))
		}
	}
	return 0
}
