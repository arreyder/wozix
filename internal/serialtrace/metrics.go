package serialtrace

import (
	"fmt"
	"io"
	"net/http"
	"slices"
	"sync"
	"time"
)

// Metrics consumes the recording from an independent follower. Consumers
// and HTTP scrape load are outside the serial owner's process.
type Metrics struct {
	mu         sync.Mutex
	wire       map[string]uint64
	frames     map[string]uint64
	payload    map[string]uint64
	requests   map[string]uint64
	results    map[[2]string]uint64
	durations  map[string]*histogram
	target     map[string]uint64
	network    map[string]uint64
	invalid    map[string]uint64
	retries    uint64
	dropped    uint64
	recoveries uint64
	available  bool
	monitor    bool
	last       time.Time
}

type histogram struct {
	count   uint64
	sum     float64
	buckets [9]uint64
}

var buckets = [...]float64{0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1, 2, 10}

func NewMetrics() *Metrics {
	return &Metrics{frames: map[string]uint64{}, wire: map[string]uint64{}, payload: map[string]uint64{}, requests: map[string]uint64{},
		results: map[[2]string]uint64{}, durations: map[string]*histogram{}, target: map[string]uint64{}, invalid: map[string]uint64{}, network: map[string]uint64{}}
}

func (m *Metrics) Observe(e Event) {
	m.mu.Lock()
	defer m.mu.Unlock()
	switch e.Kind {
	case "wire":
		m.wire[e.Direction] += uint64(len(e.Raw))
	case "frame":
		m.frames[e.Direction]++
	case "request":
		m.requests[e.Operation]++
	case "reply":
		m.results[[2]string{e.Operation, e.Result}]++
		m.latency(e.Operation, e.Duration)
		if e.Result != "ok" {
			if e.Operation == "Enter monitor" {
				m.available, m.monitor = false, false
			}
			return
		}
		m.available = true
		m.last = e.At
		switch e.Operation {
		case "Enter monitor":
			m.monitor = true
		case "Return to Applesoft":
			m.monitor = false
		case "Read memory":
			m.payload["rx"] += uint64(e.N)
		case "Write memory":
			m.payload["tx"] += uint64(e.N)
		case "Binary echo":
			m.payload["rx"] += uint64(e.N)
			m.payload["tx"] += uint64(e.N)
		}
	case "session":
		m.latency(e.Operation, e.Duration)
	case "failure":
		if e.Operation == "Invalid reply frame" {
			m.invalid[e.Result]++
		}
		if e.Operation == "Physical connection" || e.Operation == "Monitor" {
			m.available, m.monitor = false, false
		}
	case "retry":
		m.retries++
	case "dropped":
		m.dropped += uint64(e.N)
	case "apple":
		m.available, m.monitor, m.last = true, false, e.At
	case "target_counters":
		for name, n := range e.Counters {
			m.target[name] = n
		}
	case "network":
		m.network[e.Result]++
	case "recovery":
		if e.Result == "ok" {
			m.recoveries++
			m.available, m.monitor, m.last = true, false, e.At
		}
		m.latency(e.Operation, e.Duration)
	}
}

func (m *Metrics) latency(op string, d time.Duration) {
	h := m.durations[op]
	if h == nil {
		h = &histogram{}
		m.durations[op] = h
	}
	s := d.Seconds()
	h.count++
	h.sum += s
	for i, b := range buckets {
		if s <= b {
			h.buckets[i]++
		}
	}
}

func (m *Metrics) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet || r.URL.Path != "/metrics" {
		http.NotFound(w, r)
		return
	}
	// Build a snapshot under the lock, then release it before writing to a
	// potentially slow scraper.
	body := fmt.Appendf(nil, "# TYPE apple2_serial_wire_bytes_total counter\n")
	m.mu.Lock()
	for _, dir := range []string{"rx", "tx"} {
		body = fmt.Appendf(body, "apple2_serial_wire_bytes_total{direction=%q} %d\n", dir, m.wire[dir])
	}
	body = append(body, "# TYPE apple2_serial_frames_total counter\n"...)
	for _, dir := range []string{"rx", "tx"} {
		body = fmt.Appendf(body, "apple2_serial_frames_total{direction=%q} %d\n", dir, m.frames[dir])
	}
	body = append(body, "# TYPE apple2_serial_payload_bytes_total counter\n"...)
	for _, dir := range []string{"rx", "tx"} {
		body = fmt.Appendf(body, "apple2_serial_payload_bytes_total{direction=%q} %d\n", dir, m.payload[dir])
	}
	body = append(body, "# TYPE apple2_serial_requests_total counter\n"...)
	for _, key := range sortedKeys(m.requests) {
		body = fmt.Appendf(body, "apple2_serial_requests_total{operation=%q} %d\n", key, m.requests[key])
	}
	body = append(body, "# TYPE apple2_serial_results_total counter\n"...)
	for key, n := range m.results {
		body = fmt.Appendf(body, "apple2_serial_results_total{operation=%q,result=%q} %d\n", key[0], key[1], n)
	}
	body = fmt.Appendf(body, "# TYPE apple2_serial_retries_total counter\napple2_serial_retries_total %d\n", m.retries)
	body = fmt.Appendf(body, "# TYPE apple2_recording_dropped_events_total counter\napple2_recording_dropped_events_total %d\n", m.dropped)
	body = fmt.Appendf(body, "# TYPE apple2_serial_recoveries_total counter\napple2_serial_recoveries_total %d\n", m.recoveries)
	body = append(body, "# TYPE apple2_serial_invalid_replies_total counter\n"...)
	for _, reason := range []string{"crc", "length"} {
		body = fmt.Appendf(body, "apple2_serial_invalid_replies_total{reason=%q} %d\n", reason, m.invalid[reason])
	}
	body = fmt.Appendf(body, "# TYPE apple2_target_last_exchange_ok gauge\napple2_target_last_exchange_ok %d\n", bit(m.available))
	body = fmt.Appendf(body, "# TYPE apple2_monitor_last_observed_active gauge\napple2_monitor_last_observed_active %d\n", bit(m.monitor))
	last := int64(0)
	if !m.last.IsZero() {
		last = m.last.Unix()
	}
	body = fmt.Appendf(body, "# TYPE apple2_target_last_contact_timestamp_seconds gauge\napple2_target_last_contact_timestamp_seconds %d\n", last)
	body = append(body, "# TYPE apple2_monitor_snapshot gauge\n"...)
	for _, key := range sortedKeys(m.target) {
		body = fmt.Appendf(body, "apple2_monitor_snapshot{counter=%q} %d\n", key, m.target[key])
	}
	body = append(body, "# TYPE apple2_native_ipv4_packets_total counter\n"...)
	for _, key := range sortedKeys(m.network) {
		body = fmt.Appendf(body, "apple2_native_ipv4_packets_total{result=%q} %d\n", key, m.network[key])
	}
	body = append(body, "# TYPE apple2_serial_operation_seconds histogram\n"...)
	for _, key := range sortedKeys(m.durations) {
		h := m.durations[key]
		for i, b := range buckets {
			body = fmt.Appendf(body, "apple2_serial_operation_seconds_bucket{operation=%q,le=%q} %d\n", key, fmt.Sprint(b), h.buckets[i])
		}
		body = fmt.Appendf(body, "apple2_serial_operation_seconds_bucket{operation=%q,le=\"+Inf\"} %d\n", key, h.count)
		body = fmt.Appendf(body, "apple2_serial_operation_seconds_count{operation=%q} %d\n", key, h.count)
		body = fmt.Appendf(body, "apple2_serial_operation_seconds_sum{operation=%q} %g\n", key, h.sum)
	}
	m.mu.Unlock()
	w.Header().Set("Content-Type", "text/plain; version=0.0.4; charset=utf-8")
	io.WriteString(w, string(body))
}

func sortedKeys[V any](m map[string]V) []string {
	keys := make([]string, 0, len(m))
	for k := range m {
		keys = append(keys, k)
	}
	slices.Sort(keys)
	return keys
}

func bit(v bool) int {
	if v {
		return 1
	}
	return 0
}
