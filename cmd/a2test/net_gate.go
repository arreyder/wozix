package main

import (
	"fmt"
	"os"
	"slices"
)

type netRange struct {
	Min *float64 `json:"min"`
	Max *float64 `json:"max"`
}

type netGate struct {
	Emulator     string                         `json:"emulator"`
	CPU          string                         `json:"cpu"`
	CPUHz        int                            `json:"cpu_hz"`
	Speed        int                            `json:"emulator_speed"`
	Window       int                            `json:"serial_reply_credit_window"`
	MaxBinary    int64                          `json:"max_native_benchmark_binary_bytes"`
	Requirements map[string]map[string]netRange `json:"workloads"`
}

func gateMetrics(r netBenchResult) map[string]float64 {
	return map[string]float64{
		"payload_bytes_per_second": r.SentPerSecond + r.ReceivedPerSecond,
		"cycles_per_payload_byte":  r.CyclesPerByte,
		"scheduler_p99_ms":         r.SchedulerMs.P99,
		"scheduler_max_ms":         r.SchedulerMs.Max,
		"interactive_p95_ms":       r.InteractiveMs.P95,
		"fairness":                 r.Fairness,
		"gateway_rx_high_water":    float64(r.Gateway.MaxRxBuffered),
		"gateway_tx_high_water":    float64(r.Gateway.MaxTxBuffered),
		"pool_free_banks":          float64(r.PoolFreeBanks),
	}
}

func checkNetBench(capture, limits string) int {
	var report netBenchReport
	var gate netGate
	if err := readJSON(capture, &report); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 2
	}
	if err := readJSON(limits, &gate); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 2
	}
	if report.Emulator != gate.Emulator || report.CPU != gate.CPU || report.CPUHz != gate.CPUHz ||
		report.Speed != gate.Speed || report.Window != gate.Window {
		fmt.Fprintln(os.Stderr, "netbench: incompatible measurement environment")
		return 2
	}
	pass := true
	if report.Binary <= 0 || report.Binary > gate.MaxBinary {
		fmt.Printf("FAIL native binary size %d, limit %d bytes\n", report.Binary, gate.MaxBinary)
		pass = false
	}
	rows := make(map[string][]netBenchResult)
	for _, r := range report.Results {
		rows[r.Name] = append(rows[r.Name], r)
		if !r.Pass {
			fmt.Printf("FAIL %s correctness: %s\n", r.Name, r.Detail)
			pass = false
		}
	}
	for workload, requirements := range gate.Requirements {
		for key, limit := range requirements {
			var values []float64
			for _, r := range rows[workload] {
				if value, ok := gateMetrics(r)[key]; ok && value > 0 {
					values = append(values, value)
				}
			}
			if len(values) == 0 || (limit.Min == nil && limit.Max == nil) {
				fmt.Printf("FAIL missing %s %s or its bound\n", workload, key)
				pass = false
				continue
			}
			slices.Sort(values)
			value := values[(len(values)-1)/2]
			if key == "scheduler_max_ms" || key == "gateway_rx_high_water" || key == "gateway_tx_high_water" {
				value = values[len(values)-1]
			}
			if limit.Min != nil && value < *limit.Min || limit.Max != nil && value > *limit.Max {
				fmt.Printf("FAIL %s %s = %.3f\n", workload, key, value)
				pass = false
			}
		}
	}
	if !pass {
		return 1
	}
	fmt.Printf("PASS netbench against %s\n", limits)
	return 0
}
