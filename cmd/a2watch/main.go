// Command a2watch follows or replays a recorded Apple II serial session.
package main

import (
	"bufio"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"strconv"
	"strings"
	"time"
	"unicode"

	"apple2-lab/internal/serialtrace"
)

func main() {
	path := flag.String("file", "build/run/apple2-spectator.jsonl", "serial recording")
	raw := flag.Bool("raw", false, "show wire bytes and high-bit text")
	replay := flag.Bool("replay", false, "play the recording once with recorded timing")
	speed := flag.Float64("speed", 1, "replay speed multiplier")
	fromStart := flag.Bool("from-start", false, "show history before following live")
	metrics := flag.String("metrics", "", "serve Prometheus metrics on a numeric loopback address")
	quiet := flag.Bool("quiet", false, "suppress display while following metrics")
	flag.Parse()
	var meter *serialtrace.Metrics
	if *metrics != "" {
		host, port, err := net.SplitHostPort(*metrics)
		p, perr := strconv.Atoi(port)
		ip := net.ParseIP(host)
		if err != nil || perr != nil || p < 1 || p > 65535 || ip == nil || !ip.IsLoopback() || *replay {
			fmt.Fprintln(os.Stderr, "a2watch: metrics needs a numeric loopback address and port and a live recording")
			os.Exit(2)
		}
		listener, err := net.Listen("tcp", *metrics)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		meter = serialtrace.NewMetrics()
		server := &http.Server{Handler: meter, ReadHeaderTimeout: 2 * time.Second, WriteTimeout: 3 * time.Second}
		go server.Serve(listener)
		*fromStart = true
	}
	if *speed <= 0 {
		fmt.Fprintln(os.Stderr, "a2watch: replay speed must be positive")
		os.Exit(2)
	}
	if !*quiet {
		fmt.Println("APPLE IIe   /   SERIAL SPECTATOR")
		fmt.Println("APPLE = target output    HOST = operation    LINK = wire")
	}
	f, err := os.Open(*path)
	if os.IsNotExist(err) && !*replay {
		if !*quiet {
			fmt.Println("Waiting for the next serial operation…")
		}
		for os.IsNotExist(err) {
			time.Sleep(100 * time.Millisecond)
			f, err = os.Open(*path)
		}
		*fromStart = true
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	defer f.Close()
	if !*fromStart && !*replay {
		f.Seek(0, io.SeekEnd)
	}
	r := bufio.NewReader(f)
	var previous time.Time
	var pending string
	for {
		chunk, err := r.ReadString('\n')
		pending += chunk
		if err == io.EOF && !*replay {
			time.Sleep(40 * time.Millisecond)
			continue
		}
		if err != nil {
			if err != io.EOF {
				fmt.Fprintln(os.Stderr, err)
			}
			return
		}
		var e serialtrace.Event
		if json.Unmarshal([]byte(pending), &e) != nil {
			pending = ""
			continue
		}
		pending = ""
		if *replay && !previous.IsZero() {
			time.Sleep(time.Duration(float64(e.At.Sub(previous)) / *speed))
		}
		previous = e.At
		if meter != nil {
			meter.Observe(e)
		}
		if !*quiet {
			render(e, *raw)
		}
	}
}

func render(e serialtrace.Event, raw bool) {
	stamp := e.At.Local().Format("15:04:05.000")
	switch e.Kind {
	case "frame":
		return // the corresponding wire records already show the frame bytes
	case "wire":
		if !raw {
			return
		}
		for i := 0; i < len(e.Raw); i += 16 {
			b := e.Raw[i:min(i+16, len(e.Raw))]
			label := ""
			if e.Mode == "basic" {
				text := make([]byte, len(b))
				for j, c := range b {
					text[j] = c & 0x7f
				}
				label = fmt.Sprintf("  %q", text)
			}
			fmt.Printf("%s  LINK   %s %s  % X%s\n", stamp, strings.ToUpper(e.Direction), e.Mode, b, label)
		}
	case "apple":
		fmt.Printf("%s  APPLE  %s\n", stamp, clean(e.Text))
	case "target_counters":
		if e.Operation == "TCP counters" {
			fmt.Printf("%s  APPLE TCP  slots=%d/%d state=%d ports=%d/%d window=%d pending=%d retransmits=%d\n", stamp,
				e.Counters["tcp_slot_0_state"], e.Counters["tcp_slot_1_state"], e.Counters["tcp_state"],
				e.Counters["tcp_local_port"], e.Counters["tcp_remote_port"],
				e.Counters["tcp_peer_window"], e.Counters["tcp_buffered_bytes"], e.Counters["tcp_retransmissions"])
			return
		}
		if e.Operation == "IPv4 bridge counters" {
			return
		}
		if e.Operation == "IPv4 counters" {
			fmt.Printf("%s  APPLE IPv4 %s  RX=%d TX=%d ICMP=%d UDP=%d drops=%d bad sums=%d\n", stamp, clean(e.Address),
				e.Counters["ip_rx_packets"], e.Counters["ip_tx_packets"], e.Counters["ip_icmp_replies"],
				e.Counters["ip_udp_echoes"], e.Counters["ip_drops"], e.Counters["ip_checksum_failures"])
			return
		}
		fmt.Printf("%s  HOST   A2TOP counters  RX=%d TX=%d UART errors=%d overruns=%d CRC=%d replays=%d\n", stamp,
			e.Counters["uart_rx_bytes"], e.Counters["uart_tx_bytes"], e.Counters["uart_errors"], e.Counters["uart_overruns"], e.Counters["request_crc_errors"], e.Counters["reply_replays"])
	case "dropped":
		fmt.Printf("%s  HOST   recording dropped %d events\n", stamp, e.N)
	default:
		fmt.Printf("%s  HOST   %s", stamp, clean(e.Operation))
		if e.Address != "" {
			fmt.Printf(" %s", e.Address)
		}
		if e.N > 0 {
			fmt.Printf("  %d", e.N)
			if e.Total > 0 {
				fmt.Printf("/%d", e.Total)
			}
			fmt.Print(" bytes")
		}
		if e.Result != "" {
			fmt.Printf("  %s", clean(e.Result))
		}
		if e.Duration != 0 {
			fmt.Printf("  %s", e.Duration.Round(time.Microsecond))
		}
		if e.Text != "" {
			fmt.Printf("  %s", clean(e.Text))
		}
		fmt.Println()
	}
}

func clean(s string) string {
	return strings.Map(func(r rune) rune {
		if unicode.IsControl(r) {
			return ' '
		}
		return r
	}, s)
}
