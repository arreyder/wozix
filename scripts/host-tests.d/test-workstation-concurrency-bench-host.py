#!/usr/bin/env python3
# a2-host-only: yes
"""A2-2977 deterministic HOST tests for the 0/1/2/4-user concurrency harness.

Covers:
* nearest-rank p50/p95/p99 and strict bounded JSON validation;
* the deterministic mock matrix (users 0/1/2/4 x cold/warm, idle telnet/serial,
  typing fairness, bytes/s, failures, explicit cache-state separation, and
  boot-inclusive vs interval CPU separation);
* external host monotonic prompt-to-prompt parser math and malformed/rejected
  input (guest cycle/unknown timing fields, non-monotonic timestamps, misses);
* trace evidence classes: EMU_TRACE only with validated closed provenance
  (emulator, card_image_sha256, candidate_sha), TRACE_UNATTESTED/MOCK otherwise;
* iotop -b row 0 boot-inclusive vs row 1+ interval CPU parsing, cumulative
  SYS_KSTAT snapshot deltas (boot values never leak into interval math), and
  host-process CPU interval records;
* failure/fairness/cold-warm/JSON/CLI fail-closed edges;
* client-side-only session byte accounting and bounded idle-channel probes
  (dead/dropped/unsolicited channels FAIL);
* bounded live HOST smoke (0/1/4 users x warm only; --live cold rejected
  fail-closed per LIVE-01, loopback TCP/PTY/HTTP/FS) with repo-local
  scratch cleanup and zero /tmp scratch;
* EMU_TRACE provenance carried verbatim into report["provenance"] and
  the human summary (EVID-SHA-01), null for MOCK/TRACE_UNATTESTED/live;
* human-doc and host-tests.d drop-in hygiene.

Usage: python3 -I -B scripts/host-tests.d/test-workstation-concurrency-bench-host.py
"""
import ast
import copy
import importlib.util
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "scripts/bench-workstation-concurrency.py"
DOC = ROOT / "docs/architecture/workstation-tail-latency.md"
TEST_SELF = Path(__file__).resolve()


def load_tool():
    spec = importlib.util.spec_from_file_location("a2_workstation_concurrency_bench",
                                                  str(TOOL))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


bench = load_tool()


def valid_trace():
    # build_mock_trace is a closed, validated trace document.
    return copy.deepcopy(bench.build_mock_trace())


def attested_trace():
    trace = valid_trace()
    trace["target"] = "mame-apple2ee-workstation"
    trace["provenance"] = {
        "schema": bench.PROVENANCE_SCHEMA,
        "emulator": "MAME 0.285 apple2ee (profile target)",
        "card_image_sha256": "0123456789abcdef" * 4,
        "candidate_sha": "abcdef0123" * 4,
    }
    return trace


def find_run(trace, cache_state, users):
    for run in trace["runs"]:
        if run["cache_state"] == cache_state and run["users"] == users:
            return run
    raise AssertionError("missing run %s/%s" % (cache_state, users))


def temp_dir():
    build = ROOT / "build"
    build.mkdir(exist_ok=True)
    return tempfile.TemporaryDirectory(prefix="a2-2977-test-", dir=str(build))


def run_cli(*args, timeout=30):
    return subprocess.run(
        [sys.executable, "-I", "-B", str(TOOL)] + list(args),
        capture_output=True, text=True, timeout=timeout)


class PercentileAndJsonTest(unittest.TestCase):
    def test_nearest_rank_percentiles_exact(self):
        vals = list(range(1, 101))
        self.assertEqual(bench.percentile(vals, 50), 50)
        self.assertEqual(bench.percentile(vals, 95), 95)
        self.assertEqual(bench.percentile(vals, 99), 99)
        self.assertEqual(bench.percentile(vals, 100), 100)
        self.assertEqual(bench.percentile([7], 50), 7)
        self.assertEqual(bench.percentile([7], 99), 7)
        self.assertEqual(bench.percentile([10, 1, 5], 50), 5)
        self.assertEqual(bench.percentile([10, 1, 5], 95), 10)

    def test_percentile_rejects_empty_and_bad_values(self):
        for bad in ([], [1, float("nan")], [1, float("inf")], [True],
                    ["1"]):
            with self.assertRaises(bench.BenchError):
                bench.percentile(bad, 50)
        with self.assertRaises(bench.BenchError):
            bench.percentile([1], 0)
        with self.assertRaises(bench.BenchError):
            bench.percentile([1], 101)
        with self.assertRaises(bench.BenchError):
            bench.percentile([1], True)

    def test_stats_from_ns_exact_and_ordered(self):
        st = bench._stats_from_ns([30_000_000, 10_000_000, 20_000_000])
        self.assertEqual(st, {
            "n": 3,
            "p50_s": 0.02,
            "p95_s": 0.03,
            "p99_s": 0.03,
            "max_s": 0.03,
            "mean_s": 0.02,
        })
        with self.assertRaises(bench.BenchError):
            bench._stats_from_ns([])
        with self.assertRaises(bench.BenchError):
            bench._stats_from_ns([0])
        with self.assertRaises(bench.BenchError):
            bench._stats_from_ns([True])

    def test_strict_json_rejects_duplicate_nan_deep(self):
        self.assertEqual(bench.strict_json_loads('{"a": 1}'), {"a": 1})
        with self.assertRaises(bench.BenchError):
            bench.strict_json_loads('{"a": 1, "a": 2}')
        with self.assertRaises(bench.BenchError):
            bench.strict_json_loads('{"a": NaN}')
        with self.assertRaises(bench.BenchError):
            bench.strict_json_loads('{"a": Infinity}')
        deep = '{"a":' * 30 + '1' + '}' * 30
        with self.assertRaises(bench.BenchError):
            bench.strict_json_loads(deep)

    def test_selection_parsers(self):
        self.assertEqual(bench._parse_user_selection("4,0,2,1"), (0, 1, 2, 4))
        self.assertEqual(bench._parse_cache_selection("warm,cold"),
                         ("cold", "warm"))
        for bad in ("", "0,,1", "3", "-1", "0,0", "one"):
            with self.assertRaises(bench.BenchError):
                bench._parse_user_selection(bad)
        for bad in ("", "cold,cold", "tepid", "cold,"):
            with self.assertRaises(bench.BenchError):
                bench._parse_cache_selection(bad)

    def test_load_trace_file_errors_and_size_cap(self):
        with temp_dir() as td:
            p = Path(td) / "missing.json"
            with self.assertRaises(bench.BenchError):
                bench.load_trace_file(str(p))
            p = Path(td) / "small.json"
            p.write_text('{"a": 1}')
            with mock.patch.object(bench, "MAX_JSON_BYTES", 4):
                with self.assertRaises(bench.BenchError):
                    bench.load_trace_file(str(p))
            p.write_text('{"a": 1, "a": 2}')
            with self.assertRaises(bench.BenchError):
                bench.load_trace_file(str(p))


class CpuParserTest(unittest.TestCase):
    ROW0 = ("t=100.00s cpu 5% user 2% sys 93% idle  disk r/w 1.00/2.00  "
            "pipe r/w 0.50/0.25  syscalls/s 12.00  switches/s 24.00  "
            "banks 8/32 free (lazy 0, pool 4/8)  oft 2/16  pipes 0/8")
    ROW1 = ("t=0.50s cpu 20% user 10% sys 70% idle  disk r/w 3.00/4.00  "
            "pipe r/w 1.00/0.50  syscalls/s 8.00  switches/s 16.00  "
            "banks 8/32 free (lazy 0, pool 4/8)  oft 2/16  pipes 0/8")

    def test_iotop_row0_boot_vs_interval(self):
        cpu = bench.parse_iotop(self.ROW0 + "\n" + self.ROW1 + "\n")
        self.assertEqual(cpu["source"], "iotop")
        self.assertIs(cpu["boot_inclusive_excluded_from_interval"], True)
        boot = cpu["boot_inclusive"]
        interval = cpu["interval"]
        self.assertEqual(boot["scope"], "boot_inclusive")
        self.assertEqual(boot["source"], "iotop_row0")
        self.assertIs(boot["included_in_interval_metrics"], False)
        self.assertEqual(boot["real_s"], 100.0)
        self.assertEqual(boot["user_pct"], 5)
        self.assertEqual(interval["scope"], "interval")
        self.assertEqual(interval["source"], "iotop_rows_1_plus")
        self.assertIs(interval["excludes_boot_inclusive"], True)
        self.assertEqual(interval["rows_aggregated"], 1)
        self.assertEqual(interval["window_s"], 0.5)
        self.assertEqual(interval["user_pct"], 20.0)
        self.assertEqual(interval["sys_pct"], 10.0)
        self.assertEqual(interval["idle_pct"], 70.0)
        self.assertEqual(interval["syscalls_per_s"], 8.0)
        self.assertEqual(interval["switches_per_s"], 16.0)
        self.assertEqual([r["scope"] for r in cpu["rows"]],
                         ["boot_inclusive", "interval"])
        self.assertNotIn("100.0", json.dumps(interval))

    def test_iotop_multiple_interval_rows_weighted(self):
        row1 = ("t=1.00s cpu 10% user 10% sys 80% idle  disk r/w 0.00/0.00  "
                "pipe r/w 0.00/0.00  syscalls/s 4.00  switches/s 0.00")
        row2 = ("t=3.00s cpu 30% user 10% sys 60% idle  disk r/w 0.00/0.00  "
                "pipe r/w 0.00/0.00  syscalls/s 8.00  switches/s 0.00")
        cpu = bench.parse_iotop(self.ROW0 + "\n" + row1 + "\n" + row2 + "\n")
        interval = cpu["interval"]
        self.assertEqual(interval["rows_aggregated"], 2)
        self.assertEqual(interval["window_s"], 4.0)
        self.assertEqual(interval["user_pct"], 25.0)
        self.assertEqual(interval["sys_pct"], 10.0)
        self.assertEqual(interval["idle_pct"], 65.0)
        self.assertEqual(interval["syscalls_per_s"], 7.0)
        self.assertEqual(cpu["boot_inclusive"]["real_s"], 100.0)

    def test_iotop_rejects_boot_only_and_malformed(self):
        with self.assertRaises(bench.BenchError):
            bench.parse_iotop(self.ROW0 + "\n")
        with self.assertRaises(bench.BenchError):
            bench.parse_iotop("")
        with self.assertRaises(bench.BenchError):
            bench.parse_iotop("t=oops cpu 1% user 2% sys 97% idle\n")
        with self.assertRaises(bench.BenchError):
            bench.parse_iotop(self.ROW0 + "\n" +
                              self.ROW1.replace("cpu 20% user", "cpu 120% user"))
        with self.assertRaises(bench.BenchError):
            bench.parse_iotop(self.ROW0 + "\n" +
                              self.ROW1.replace("disk r/w 3.00/4.00",
                                                 "disk r/w broken"))
        with self.assertRaises(bench.BenchError):
            bench.parse_iotop(self.ROW0 + "\n" +
                              self.ROW1.replace("70% idle", "10% idle"))
        # Non-row iotop process/header/footer lines are ignored.
        extra = "  pid st bk  %cpu cpu      d_cpu   fds brk wchan\n"
        cpu = bench.parse_iotop(extra + self.ROW0 + "\n" + self.ROW1 + "\n")
        self.assertEqual(cpu["interval"]["window_s"], 0.5)

    def snapshots(self):
        return [
            {"host_monotonic_ns": 100, "ticks": 100000, "idle_ticks": 90000,
             "kern_ticks": 5000, "syscalls": 1000, "switches": 2000,
             "mli_reads": 50, "mli_writes": 20, "pipe_reads": 10,
             "pipe_writes": 5},
            {"host_monotonic_ns": 200, "ticks": 100600, "idle_ticks": 90300,
             "kern_ticks": 5060, "syscalls": 1100, "switches": 2200,
             "mli_reads": 60, "mli_writes": 25, "pipe_reads": 12,
             "pipe_writes": 5},
        ]

    def test_snapshots_interval_delta_excludes_boot(self):
        cpu = bench.parse_cpu_snapshots(self.snapshots())
        self.assertEqual(cpu["source"], "snapshots")
        self.assertIs(cpu["boot_inclusive_excluded_from_interval"], True)
        boot = cpu["boot_inclusive"]
        iv = cpu["interval"]
        self.assertEqual(boot["scope"], "boot_inclusive")
        self.assertIs(boot["included_in_interval_metrics"], False)
        self.assertEqual(boot["ticks"], 100000)
        self.assertEqual(boot["idle_ticks"], 90000)
        self.assertEqual(iv["scope"], "interval")
        self.assertIs(iv["excludes_boot_inclusive"], True)
        self.assertEqual(iv["ticks"], 600)
        self.assertEqual(iv["idle_ticks"], 300)
        self.assertEqual(iv["kern_ticks"], 60)
        self.assertEqual(iv["sys_ticks"], 60)
        self.assertEqual(iv["user_ticks"], 240)
        self.assertEqual(iv["busy_ticks"], 300)
        self.assertEqual(iv["window_s"], 10.0)
        self.assertEqual(iv["user_pct"], 40.0)
        self.assertEqual(iv["sys_pct"], 10.0)
        self.assertEqual(iv["idle_pct"], 50.0)
        self.assertEqual(iv["syscalls"], 100)
        self.assertEqual(iv["syscalls_per_s"], 10.0)
        self.assertEqual(iv["mli_reads"], 10)
        self.assertEqual(iv["mli_reads_per_s"], 1.0)
        self.assertNotIn(100000, [iv.get("ticks"), iv.get("idle_ticks")])

    def test_snapshots_reject_bad_shapes(self):
        with self.assertRaises(bench.BenchError):
            bench.parse_cpu_snapshots(self.snapshots()[:1])
        bad = self.snapshots()
        bad[1]["host_monotonic_ns"] = 100
        with self.assertRaises(bench.BenchError):
            bench.parse_cpu_snapshots(bad)
        bad = self.snapshots()
        bad[1]["ticks"] = 99999
        with self.assertRaises(bench.BenchError):
            bench.parse_cpu_snapshots(bad)
        bad = self.snapshots()
        bad[1]["idle_ticks"] = 1000000
        with self.assertRaises(bench.BenchError):
            bench.parse_cpu_snapshots(bad)
        bad = self.snapshots()
        bad[1]["kern_ticks"] = 100000
        with self.assertRaises(bench.BenchError):
            bench.parse_cpu_snapshots(bad)
        bad = self.snapshots()
        bad[1]["ticks"] = True
        with self.assertRaises(bench.BenchError):
            bench.parse_cpu_snapshots(bad)
        bad = self.snapshots()
        del bad[0]["syscalls"]
        with self.assertRaises(bench.BenchError):
            bench.parse_cpu_snapshots(bad)
        bad = self.snapshots()
        bad[0]["extra"] = 1
        with self.assertRaises(bench.BenchError):
            bench.parse_cpu_snapshots(bad)

    def test_host_cpu_and_mutual_exclusion(self):
        cpu = bench.parse_host_cpu({
            "boot_inclusive_ns": 123_000_000,
            "interval_user_ns": 200_000_000,
            "interval_sys_ns": 100_000_000,
            "window_ns": 1_000_000_000,
        })
        self.assertEqual(cpu["source"], "host_process_cpu")
        self.assertEqual(cpu["boot_inclusive"]["scope"], "boot_inclusive")
        self.assertEqual(cpu["boot_inclusive"]["cumulative_cpu_s"], 0.123)
        self.assertIs(cpu["boot_inclusive"]["included_in_interval_metrics"],
                      False)
        iv = cpu["interval"]
        self.assertEqual(iv["scope"], "interval")
        self.assertIs(iv["excludes_boot_inclusive"], True)
        self.assertEqual(iv["user_pct"], 20.0)
        self.assertEqual(iv["sys_pct"], 10.0)
        self.assertEqual(iv["idle_pct"], 70.0)
        for bad in (0, -1):
            with self.assertRaises(bench.BenchError):
                bench.parse_host_cpu({
                    "boot_inclusive_ns": 0,
                    "interval_user_ns": 0,
                    "interval_sys_ns": 0,
                    "window_ns": bad,
                })
        with self.assertRaises(bench.BenchError):
            bench.parse_host_cpu({
                "boot_inclusive_ns": 0, "interval_user_ns": 0,
                "interval_sys_ns": 0, "window_ns": 1, "extra": 1,
            })
        with self.assertRaises(bench.BenchError):
            bench.parse_cpu({"iotop": self.ROW0 + "\n" + self.ROW1,
                             "snapshots": self.snapshots()})
        with self.assertRaises(bench.BenchError):
            bench.parse_cpu({})


class MockMatrixTest(unittest.TestCase):
    def test_full_matrix_shape_and_separation(self):
        r = bench.run_mock()
        self.assertEqual(r["schema"], "a2-workstation-concurrency-bench-v1")
        self.assertEqual(r["mode"], "mock")
        self.assertEqual(r["evidence_class"], "MOCK")
        self.assertEqual(r["users"], [0, 1, 2, 4])
        self.assertEqual(r["cache_states"], ["cold", "warm"])
        self.assertEqual(r["cache_state_separation"],
                         {"separated": True, "pooled": False,
                          "states": ["cold", "warm"]})
        self.assertEqual(len(r["runs"]), 8)
        self.assertEqual(r["failure_count"], 0)
        self.assertEqual(r["failures"], [])
        self.assertIs(r["pass"], True)
        combos = [(x["cache_state"], x["users"]) for x in r["runs"]]
        self.assertEqual(combos, [(s, u) for s in ("cold", "warm")
                                  for u in (0, 1, 2, 4)])
        self.assertEqual(set(r["by_cache_state"]), {"cold", "warm"})
        self.assertNotIn("pooled", r["by_cache_state"])
        self.assertNotIn("combined", r["by_cache_state"])
        self.assertEqual(len(r["by_cache_state"]["cold"]), 4)
        self.assertEqual(len(r["by_cache_state"]["warm"]), 4)

    def test_each_run_workloads_cpu_fairness(self):
        r = bench.run_mock()
        for run in r["runs"]:
            users = run["users"]
            state = run["cache_state"]
            self.assertEqual(run["cache_state"], state)
            self.assertEqual(run["topology"]["users"], users)
            self.assertEqual(run["topology"]["cache_state"], state)
            self.assertEqual(run["topology"]["idle_telnet_channels"], 1)
            self.assertEqual(run["topology"]["idle_serial_channels"], 1)
            self.assertEqual(run["topology"]["prompt_clock"],
                             "host_monotonic")
            wl = run["workloads"]
            self.assertEqual(set(wl), set(bench.WORKLOADS))
            for name in ("idle_telnet", "idle_serial"):
                self.assertEqual(wl[name]["failures"], 0)
                self.assertIs(wl[name]["pass"], True)
                self.assertEqual(wl[name]["bytes"], 0)
                self.assertEqual(wl[name]["bytes_s"], 0.0)
                self.assertGreater(wl[name]["window_s"], 0)
            for name in ("http", "fs"):
                self.assertIs(wl[name]["pass"], True)
                self.assertEqual(wl[name]["failures"], 0)
                self.assertGreater(wl[name]["n"], 0)
                self.assertGreater(wl[name]["bytes"], 0)
                self.assertGreater(wl[name]["bytes_s"], 0)
                self.assertGreater(wl[name]["ops_s"], 0)
                self.assertLessEqual(wl[name]["p50_s"],
                                     wl[name]["p95_s"])
                self.assertLessEqual(wl[name]["p95_s"],
                                     wl[name]["p99_s"])
                self.assertLessEqual(wl[name]["p99_s"],
                                     wl[name]["max_s"])
            self.assertEqual(wl["fs"]["entries"], 212 * 2)
            t = wl["typing"]
            self.assertEqual(t["expected_users"], users)
            self.assertEqual(t["active_users"], users)
            self.assertEqual(t["failures"], 0)
            self.assertIs(t["fairness"]["applicable"], users > 0)
            self.assertIs(t["fairness"]["fair"], True)
            self.assertEqual(t["fairness"]["limit_ratio"], 4.0)
            if users == 0:
                self.assertEqual(t["n"], 0)
                self.assertEqual(t["per_user"], {})
                self.assertIsNone(t["p50_s"])
                self.assertEqual(t["fairness"]["sample_counts"], {})
                self.assertEqual(t["fairness"]["failure_users"], [])
                self.assertEqual(t["fairness"]["bytes_counts"], {})
                self.assertIsNone(t["fairness"]["bytes_jain_index"])
            else:
                self.assertEqual(t["n"], users * 5)
                self.assertEqual(set(t["per_user"]),
                                 {str(u) for u in range(users)})
                self.assertEqual(t["fairness"]["sample_counts"],
                                 {str(u): 5 for u in range(users)})
                self.assertEqual(set(t["fairness"]["bytes_counts"]),
                                 {str(u) for u in range(users)})
                self.assertEqual(t["fairness"]["sample_jain_index"], 1.0)
                self.assertGreater(t["fairness"]["bytes_jain_index"], 0)
                self.assertLessEqual(t["fairness"]["bytes_jain_index"], 1.0)
                self.assertGreater(t["fairness"]["max_min_p50_ratio"], 0)
                self.assertLessEqual(t["fairness"]["max_min_p50_ratio"], 4.0)
                self.assertLessEqual(t["fairness"]["max_min_p99_ratio"], 4.0)
                self.assertLessEqual(t["fairness"]["latency_jain_index"], 1.0)
                self.assertEqual(t["fairness"]["sample_jain_index"], 1.0)
                expected_transport = {0: "telnet", 1: "serial",
                                      2: "local_vc", 3: "local_vc"}
                for u in range(users):
                    self.assertEqual(
                        t["per_user"][str(u)]["transport"],
                        expected_transport[u])
                    self.assertEqual(t["per_user"][str(u)]["n"], 5)
                    self.assertGreater(t["per_user"][str(u)]["bytes"], 0)
                    self.assertGreater(t["per_user"][str(u)]["bytes_s"], 0)
            cpu = run["cpu"]
            self.assertEqual(cpu["source"], "iotop")
            self.assertIs(cpu["boot_inclusive_excluded_from_interval"], True)
            boot = cpu["boot_inclusive"]
            iv = cpu["interval"]
            self.assertEqual(boot["scope"], "boot_inclusive")
            self.assertIs(boot["included_in_interval_metrics"], False)
            self.assertGreater(boot["real_s"], 4000)
            self.assertEqual(iv["scope"], "interval")
            self.assertIs(iv["excludes_boot_inclusive"], True)
            self.assertEqual(iv["window_s"], 1.0)
            self.assertEqual(iv["rows_aggregated"], 2)
            self.assertEqual([x["scope"] for x in cpu["rows"]],
                             ["boot_inclusive", "interval", "interval"])
            self.assertNotIn(boot["real_s"], [iv["window_s"]])

    def test_cold_and_warm_not_pooled_and_ordered(self):
        r = bench.run_mock()
        for users in (1, 2, 4):
            cold = find_run(r, "cold", users)["workloads"]
            warm = find_run(r, "warm", users)["workloads"]
            self.assertGreater(cold["typing"]["p99_s"],
                               warm["typing"]["p99_s"])
            self.assertGreater(cold["http"]["p99_s"],
                               warm["http"]["p99_s"])
            self.assertGreater(cold["fs"]["p99_s"],
                               warm["fs"]["p99_s"])
            self.assertNotEqual(
                find_run(r, "cold", users)["cpu"]["interval"]["user_pct"],
                find_run(r, "warm", users)["cpu"]["interval"]["user_pct"])

    def test_mock_byte_identical_and_pure(self):
        a = json.dumps(bench.run_mock(), sort_keys=True)
        b = json.dumps(bench.run_mock(), sort_keys=True)
        self.assertEqual(a, b)
        boom = mock.Mock(side_effect=AssertionError("I/O in mock mode"))
        with mock.patch.object(bench.time, "monotonic_ns", boom), \
                mock.patch.object(bench.time, "perf_counter_ns", boom), \
                mock.patch.object(bench.time, "monotonic", boom), \
                mock.patch.object(bench.socket, "socket", boom), \
                mock.patch.object(bench.threading, "Thread", boom):
            r = bench.run_mock(users_list=(0, 1), cache_states=("cold",))
            self.assertEqual(r["users"], [0, 1])
            self.assertEqual(r["cache_states"], ["cold"])
            self.assertTrue(r["pass"])

    def test_mock_cli_json_and_modes(self):
        p1 = run_cli("--mock", "--json")
        p2 = run_cli("--mock", "--json")
        self.assertEqual(p1.returncode, 0, p1.stderr)
        self.assertEqual(p2.returncode, 0, p2.stderr)
        self.assertEqual(p1.stdout, p2.stdout)
        self.assertEqual(p1.stderr, "")
        r = json.loads(p1.stdout)
        self.assertEqual(r["mode"], "mock")
        self.assertEqual(len(r["runs"]), 8)
        # Default (no mode flag) is mock; human output says PASS.
        p3 = run_cli("--users", "0", "--cache-states", "cold")
        self.assertEqual(p3.returncode, 0, p3.stderr)
        self.assertIn("PASS", p3.stdout)
        p4 = run_cli("--mock", "--users", "4", "--cache-states", "warm",
                     "--json")
        self.assertEqual(p4.returncode, 0, p4.stderr)
        r4 = json.loads(p4.stdout)
        self.assertEqual(len(r4["runs"]), 1)
        self.assertEqual(r4["runs"][0]["users"], 4)
        self.assertEqual(r4["runs"][0]["cache_state"], "warm")


class TraceParserTest(unittest.TestCase):
    def test_trace_evidence_class_requires_validated_provenance(self):
        with temp_dir() as td:
            td = Path(td)
            # Mock-generated trace through --trace is MOCK, never EMU_TRACE.
            mp = td / "mock.json"
            mp.write_text(json.dumps(valid_trace()))
            r = bench.run_trace(str(mp))
            self.assertEqual(r["mode"], "trace")
            self.assertEqual(r["evidence_class"], "MOCK")
            self.assertEqual(r["target"], "mock-deterministic")
            self.assertIsNone(r["provenance"])
            self.assertTrue(r["pass"])
            # Unprovenanced synthetic trace is honestly unattested.
            syn = valid_trace()
            syn["target"] = "host-synthetic"
            sp = td / "synthetic.json"
            sp.write_text(json.dumps(syn))
            r = bench.run_trace(str(sp))
            self.assertEqual(r["evidence_class"], "TRACE_UNATTESTED")
            self.assertIsNone(r["provenance"])
            self.assertTrue(r["pass"])
            c = run_cli("--trace", str(sp), "--json")
            self.assertEqual(c.returncode, 0, c.stderr)
            self.assertEqual(json.loads(c.stdout)["evidence_class"],
                             "TRACE_UNATTESTED")
            # A fully attested trace is the only path to EMU_TRACE.
            ap = td / "attested.json"
            ap.write_text(json.dumps(attested_trace()))
            r = bench.run_trace(str(ap))
            self.assertEqual(r["evidence_class"], "EMU_TRACE")
            self.assertTrue(r["pass"])
            # EVID-SHA-01 (A2-3427): validated provenance is carried into
            # the report verbatim so EMU_TRACE reports are tied to the
            # exact emulator/card/candidate the producer declared.
            expected_prov = attested_trace()["provenance"]
            self.assertEqual(r["provenance"], expected_prov)
            self.assertEqual(r["provenance"]["emulator"],
                             "MAME 0.285 apple2ee (profile target)")
            self.assertEqual(r["provenance"]["card_image_sha256"],
                             "0123456789abcdef" * 4)
            self.assertEqual(r["provenance"]["candidate_sha"],
                             "abcdef0123" * 4)
            summary = bench._human_summary(r)
            self.assertIn(expected_prov["emulator"], summary)
            self.assertIn(expected_prov["card_image_sha256"], summary)
            self.assertIn(expected_prov["candidate_sha"], summary)
            c = run_cli("--trace", str(ap), "--json")
            self.assertEqual(c.returncode, 0, c.stderr)
            cli_r = json.loads(c.stdout)
            self.assertEqual(cli_r["evidence_class"], "EMU_TRACE")
            self.assertEqual(cli_r["provenance"], expected_prov)
            # Human (non-JSON) CLI summary shows provenance too.
            c = run_cli("--trace", str(ap))
            self.assertEqual(c.returncode, 0, c.stderr)
            self.assertIn("provenance[a2-trace-provenance-v1]", c.stdout)
            self.assertIn(expected_prov["candidate_sha"], c.stdout)
            # Direct scoring API applies the same classification.
            self.assertEqual(
                bench.score_trace_document(valid_trace())["evidence_class"],
                "MOCK")
            self.assertEqual(
                bench.score_trace_document(syn)["evidence_class"],
                "TRACE_UNATTESTED")
            self.assertEqual(
                bench.score_trace_document(attested_trace())["evidence_class"],
                "EMU_TRACE")
            with self.assertRaises(bench.BenchError):
                bench.score_trace_document(syn, mode="trace",
                                           evidence_class="EMU_TRACE")
            # Closed provenance schema rejects missing, extra and malformed
            # fields, and mock targets cannot claim emulator provenance.
            bad_cases = []

            def add_bad(mutator):
                t = attested_trace()
                mutator(t, t["provenance"])
                bad_cases.append(t)

            add_bad(lambda t, p: p.pop("candidate_sha"))
            add_bad(lambda t, p: p.__setitem__("extra", 1))
            add_bad(lambda t, p: p.__setitem__("schema", "wrong"))
            add_bad(lambda t, p: p.__setitem__("emulator", ""))
            add_bad(lambda t, p: p.__setitem__("card_image_sha256", "abc"))
            add_bad(lambda t, p: p.__setitem__("card_image_sha256", "A" * 64))
            add_bad(lambda t, p: p.__setitem__("candidate_sha", "abc"))
            add_bad(lambda t, p: p.__setitem__("candidate_sha", "G" * 40))
            add_bad(lambda t, p: t.__setitem__("target", "mock-deterministic"))
            add_bad(lambda t, p: t.__setitem__("provenance", []))
            for idx, bad_doc in enumerate(bad_cases):
                with self.assertRaises(bench.BenchError, msg="case %d" % idx):
                    bench.score_trace_document(bad_doc)
            bp = td / "bad-provenance.json"
            bp.write_text(json.dumps(bad_cases[0]))
            c = run_cli("--trace", str(bp), "--json")
            self.assertEqual(c.returncode, 2)
            self.assertIn("error:", c.stderr)
            self.assertNotIn("Traceback", c.stderr)

    def test_prompt_to_prompt_external_host_timing_exact(self):
        trace = valid_trace()
        run = find_run(trace, "cold", 1)
        run["typing"][0]["prompts"] = [
            {"host_monotonic_ns": 1_000_000_000, "bytes": 0},
            {"host_monotonic_ns": 1_025_000_000, "bytes": 100},
            {"host_monotonic_ns": 1_075_000_000, "bytes": 200},
        ]
        out = bench.parse_run(run)
        t = out["workloads"]["typing"]
        u = t["per_user"]["0"]
        self.assertEqual(t["n"], 2)
        self.assertEqual(t["p50_s"], 0.025)
        self.assertEqual(t["p95_s"], 0.05)
        self.assertEqual(t["p99_s"], 0.05)
        self.assertEqual(t["max_s"], 0.05)
        self.assertEqual(u["p50_s"], 0.025)
        self.assertEqual(u["p99_s"], 0.05)
        self.assertEqual(u["bytes"], 300)
        self.assertEqual(u["bytes_s"], 4000.0)
        self.assertEqual(u["transport"], "telnet")
        self.assertEqual(t["window_s"], 0.075)
        self.assertEqual(t["fairness"]["p99_s"], {"0": 0.05})

    def test_prompt_timing_rejects_guest_or_malformed_clock(self):
        trace = valid_trace()
        run = find_run(trace, "cold", 1)
        cases = []
        bad = copy.deepcopy(run)
        bad["typing"][0]["prompts"][2]["host_monotonic_ns"] = 1
        cases.append(bad)
        bad = copy.deepcopy(run)
        bad["typing"][0]["prompts"][2]["host_monotonic_ns"] = \
            bad["typing"][0]["prompts"][1]["host_monotonic_ns"]
        cases.append(bad)
        bad = copy.deepcopy(run)
        bad["typing"][0]["prompts"] = bad["typing"][0]["prompts"][:1]
        cases.append(bad)
        bad = copy.deepcopy(run)
        bad["typing"][0]["prompts"][0]["bytes"] = True
        cases.append(bad)
        bad = copy.deepcopy(run)
        bad["typing"][0]["prompts"][0]["guest_cycles_ns"] = 123
        cases.append(bad)
        bad = copy.deepcopy(run)
        del bad["typing"][0]["prompts"][1]["host_monotonic_ns"]
        bad["typing"][0]["prompts"][1]["guest_cycles"] = 123
        cases.append(bad)
        bad = copy.deepcopy(run)
        bad["typing"][0]["prompts"][0]["metric"] = "guest_cycles"
        cases.append(bad)
        bad = copy.deepcopy(run)
        bad["typing"][0]["user"] = 1
        cases.append(bad)
        bad = copy.deepcopy(run)
        del bad["typing"][0]
        cases.append(bad)
        bad = copy.deepcopy(run)
        bad["typing"].append(copy.deepcopy(bad["typing"][0]))
        cases.append(bad)
        for idx, candidate in enumerate(cases):
            with self.assertRaises(bench.BenchError, msg="case %d" % idx):
                bench.parse_run(candidate)

    def test_zero_users_rejects_typing_session(self):
        trace = valid_trace()
        run = find_run(trace, "cold", 0)
        run["typing"] = copy.deepcopy(find_run(trace, "cold", 1)["typing"])
        with self.assertRaises(bench.BenchError):
            bench.parse_run(run)

    def test_http_fs_idle_failure_accounting(self):
        trace = valid_trace()
        run = find_run(trace, "cold", 1)
        run["http"][1]["ok"] = False
        r = bench.score_trace_document(trace)
        self.assertIs(r["pass"], False)
        self.assertEqual(r["failure_count"], 1)
        out = find_run(r, "cold", 1)
        self.assertEqual(out["failures"], 1)
        self.assertEqual(out["workloads"]["http"]["failures"], 1)
        self.assertEqual(out["workloads"]["http"]["count"], 4)
        self.assertEqual(out["workloads"]["http"]["ok_count"], 3)
        self.assertEqual(out["workloads"]["http"]["pass"], False)
        self.assertIn("http: 1 failure(s)",
                      out["failure_reasons"][0])
        self.assertEqual(r["failures"][0]["cache_state"], "cold")
        self.assertEqual(r["failures"][0]["users"], 1)

        trace = valid_trace()
        run = find_run(trace, "cold", 1)
        run["fs"][0]["ok"] = False
        r = bench.score_trace_document(trace)
        self.assertEqual(r["failure_count"], 1)
        self.assertFalse(find_run(r, "cold", 1)["workloads"]["fs"]["pass"])

        trace = valid_trace()
        run = find_run(trace, "cold", 1)
        run["idle"]["telnet"]["failures"] = 2
        r = bench.score_trace_document(trace)
        self.assertEqual(r["failure_count"], 2)
        out = find_run(r, "cold", 1)
        self.assertEqual(out["workloads"]["idle_telnet"]["failures"], 2)
        self.assertFalse(out["workloads"]["idle_telnet"]["pass"])

    def test_all_failed_requests_fail_closed(self):
        trace = valid_trace()
        run = find_run(trace, "cold", 0)
        for rec in run["http"]:
            rec["ok"] = False
        with self.assertRaises(bench.BenchError):
            bench.score_trace_document(trace)
        trace = valid_trace()
        run = find_run(trace, "cold", 0)
        run["fs"] = []
        with self.assertRaises(bench.BenchError):
            bench.score_trace_document(trace)

    def test_fairness_skew_fails_but_boundary_passes(self):
        trace = valid_trace()
        run = find_run(trace, "cold", 2)
        # User 0 stays ~20 ms; user 1 becomes ~100 ms (ratio > 4).
        prompts = run["typing"][1]["prompts"]
        t = prompts[0]["host_monotonic_ns"]
        prompts[:] = [{"host_monotonic_ns": t, "bytes": 0}]
        for i in range(5):
            t += 400_000_000
            prompts.append({"host_monotonic_ns": t, "bytes": 100})
        r = bench.score_trace_document(trace)
        self.assertIs(r["pass"], False)
        self.assertEqual(r["failure_count"], 1)
        out = find_run(r, "cold", 2)
        fair = out["workloads"]["typing"]["fairness"]
        self.assertIs(fair["applicable"], True)
        self.assertIs(fair["fair"], False)
        self.assertGreater(fair["max_min_p99_ratio"], 4.0)
        self.assertIn("typing fairness", " ".join(out["failure_reasons"]))
        self.assertIn("p99 spread", " ".join(fair["reasons"]))
        with temp_dir() as td:
            p = Path(td) / "skew.json"
            p.write_text(json.dumps(trace))
            c = run_cli("--trace", str(p), "--json")
            self.assertEqual(c.returncode, 1, c.stderr)
            self.assertEqual(json.loads(c.stdout)["failure_count"], 1)

        # Exact 4x p99 ratio is accepted (limit_ratio is inclusive <=).
        trace = valid_trace()
        run = find_run(trace, "cold", 2)
        for user, interval in ((0, 10_000_000), (1, 40_000_000)):
            prompts = run["typing"][user]["prompts"]
            t = prompts[0]["host_monotonic_ns"]
            prompts[:] = [{"host_monotonic_ns": t, "bytes": 0}]
            for _ in range(5):
                t += interval
                prompts.append({"host_monotonic_ns": t, "bytes": 100})
        out = find_run(bench.score_trace_document(trace), "cold", 2)
        self.assertIs(out["workloads"]["typing"]["fairness"]["fair"], True)
        self.assertEqual(
            out["workloads"]["typing"]["fairness"]["max_min_p99_ratio"], 4.0)

        # A single user has trivially fair ratio 1.0.
        r1 = bench.run_mock(users_list=(1,), cache_states=("warm",))
        self.assertEqual(
            find_run(r1, "warm", 1)["workloads"]["typing"]["fairness"][
                "max_min_p99_ratio"], 1.0)

        # User failure marks fairness false even with equal latencies.
        trace = valid_trace()
        run = find_run(trace, "cold", 2)
        run["typing"][1]["failures"] = 1
        out = find_run(bench.score_trace_document(trace), "cold", 2)
        self.assertFalse(out["workloads"]["typing"]["fairness"]["fair"])
        self.assertIn(1, out["workloads"]["typing"]["fairness"]["failure_users"])

    def test_submicrosecond_typing_intervals_fairness_from_raw_ns(self):
        # A valid 400 ns prompt interval rounds to 0.0 s; fairness must use
        # raw ns percentiles (no ZeroDivisionError, no bypassed ratio).
        trace = valid_trace()
        run = find_run(trace, "cold", 2)
        for user, interval in ((0, 400), (1, 2_000_000_000)):
            prompts = run["typing"][user]["prompts"]
            t = prompts[0]["host_monotonic_ns"]
            prompts[:] = [{"host_monotonic_ns": t, "bytes": 0}]
            for _ in range(5):
                t += interval
                prompts.append({"host_monotonic_ns": t, "bytes": 100})
        out = bench.parse_run(run)
        fair = out["workloads"]["typing"]["fairness"]
        self.assertEqual(out["workloads"]["typing"]["per_user"]["0"]["p99_s"],
                         0.0)
        self.assertEqual(fair["max_min_p50_ratio"], 5000000.0)
        self.assertEqual(fair["max_min_p99_ratio"], 5000000.0)
        self.assertIs(fair["fair"], False)
        self.assertIn("p99 spread", " ".join(fair["reasons"]))
        self.assertIsNotNone(fair["latency_jain_index"])
        # Equal sub-microsecond intervals stay fair with ratio 1.0.
        for user in (0, 1):
            prompts = run["typing"][user]["prompts"]
            t = prompts[0]["host_monotonic_ns"]
            prompts[:] = [{"host_monotonic_ns": t, "bytes": 0}]
            for _ in range(5):
                t += 400
                prompts.append({"host_monotonic_ns": t, "bytes": 100})
        fair = bench.parse_run(run)["workloads"]["typing"]["fairness"]
        self.assertIs(fair["fair"], True)
        self.assertEqual(fair["max_min_p99_ratio"], 1.0)
        self.assertEqual(fair["latency_jain_index"], 1.0)

    def test_cold_warm_matrix_validation(self):
        trace = valid_trace()
        # duplicate combo
        dup = copy.deepcopy(trace)
        dup["runs"].append(copy.deepcopy(find_run(dup, "cold", 1)))
        with self.assertRaises(bench.BenchError):
            bench.score_trace_document(dup)
        # missing combo
        missing = copy.deepcopy(trace)
        missing["runs"] = [x for x in missing["runs"]
                           if not (x["cache_state"] == "warm" and
                                   x["users"] == 0)]
        with self.assertRaises(bench.BenchError):
            bench.score_trace_document(missing)
        # unknown cache state and user
        bad = valid_trace()
        find_run(bad, "cold", 1)["cache_state"] = "tepid"
        with self.assertRaises(bench.BenchError):
            bench.score_trace_document(bad)
        bad = valid_trace()
        find_run(bad, "cold", 1)["users"] = 3
        with self.assertRaises(bench.BenchError):
            bench.score_trace_document(bad)
        # selecting a subset requires exactly that subset
        with self.assertRaises(bench.BenchError):
            bench.score_trace_document(trace, users_list=(1,),
                                       cache_states=("cold",))
        sub = copy.deepcopy(trace)
        sub["runs"] = [x for x in sub["runs"]
                       if x["cache_state"] == "warm" and x["users"] == 4]
        r = bench.score_trace_document(sub, users_list=(4,),
                                       cache_states=("warm",))
        self.assertEqual(r["users"], [4])
        self.assertEqual(r["cache_states"], ["warm"])
        self.assertEqual(len(r["runs"]), 1)
        self.assertNotIn("cold", r["by_cache_state"])

    def test_run_keys_and_top_schema_validation(self):
        trace = valid_trace()
        bad = copy.deepcopy(trace)
        find_run(bad, "cold", 0)["unexpected"] = 1
        with self.assertRaises(bench.BenchError):
            bench.score_trace_document(bad)
        bad = copy.deepcopy(trace)
        bad["schema"] = "wrong"
        with self.assertRaises(bench.BenchError):
            bench.score_trace_document(bad)
        bad = copy.deepcopy(trace)
        bad["runs"] = {}
        with self.assertRaises(bench.BenchError):
            bench.score_trace_document(bad)
        bad = copy.deepcopy(trace)
        bad["unknown_top"] = 1
        with self.assertRaises(bench.BenchError):
            bench.score_trace_document(bad)
        bad = copy.deepcopy(trace)
        bad["target"] = 123
        with self.assertRaises(bench.BenchError):
            bench.score_trace_document(bad)
        bad = copy.deepcopy(trace)
        find_run(bad, "cold", 0)["cpu"] = {"snapshots": [
            {"host_monotonic_ns": 1, "ticks": 1, "idle_ticks": 0,
             "kern_ticks": 0, "syscalls": 0, "switches": 0}
        ]}
        with self.assertRaises(bench.BenchError):
            bench.score_trace_document(bad)

    def test_scored_snapshot_cpu_keeps_boot_out_of_interval(self):
        trace = valid_trace()
        run = find_run(trace, "cold", 1)
        run["cpu"] = {"snapshots": CpuParserTest().snapshots()}
        out = find_run(bench.score_trace_document(trace), "cold", 1)
        cpu = out["cpu"]
        self.assertEqual(cpu["source"], "snapshots")
        self.assertEqual(cpu["boot_inclusive"]["ticks"], 100000)
        self.assertIs(cpu["boot_inclusive"]["included_in_interval_metrics"],
                      False)
        self.assertEqual(cpu["interval"]["ticks"], 600)
        self.assertEqual(cpu["interval"]["user_pct"], 40.0)
        self.assertEqual(cpu["interval"]["window_s"], 10.0)

    def test_trace_cli_fail_closed_exit_codes(self):
        with temp_dir() as td:
            td = Path(td)
            # missing file
            c = run_cli("--trace", str(td / "nope.json"), "--json")
            self.assertEqual(c.returncode, 2)
            self.assertIn("error:", c.stderr)
            self.assertNotIn("Traceback", c.stderr)
            # malformed JSON
            bad = td / "bad.json"
            bad.write_text("{")
            c = run_cli("--trace", str(bad))
            self.assertEqual(c.returncode, 2)
            self.assertIn("error:", c.stderr)
            self.assertNotIn("Traceback", c.stderr)
            # duplicate key JSON
            bad.write_text('{"schema":"x","schema":"y","runs":[]}')
            c = run_cli("--trace", str(bad))
            self.assertEqual(c.returncode, 2)
            # valid matrix but HTTP failure -> exit 1
            trace = valid_trace()
            find_run(trace, "cold", 1)["http"][0]["ok"] = False
            p = td / "fail.json"
            p.write_text(json.dumps(trace))
            c = run_cli("--trace", str(p), "--json")
            self.assertEqual(c.returncode, 1, c.stderr)
            self.assertFalse(json.loads(c.stdout)["pass"])
            # usage errors
            for bad_args in (
                ("--users", "3", "--mock"),
                ("--users", "0,0", "--mock"),
                ("--cache-states", "cold,cold", "--mock"),
                ("--mock", "--live"),
                ("--live", "--live-ops-per-user", "0"),
                ("--live", "--live-http-ops", "0"),
                ("--live", "--live-fs-ops", "0"),
            ):
                c = run_cli(*bad_args, "--json")
                self.assertEqual(c.returncode, 2, bad_args)
                self.assertNotIn("Traceback", c.stderr)

    def test_huge_integer_and_bool_rejections(self):
        trace = valid_trace()
        run = find_run(trace, "cold", 1)
        run["typing"][0]["prompts"][0]["host_monotonic_ns"] = \
            bench.MAX_SEQ_INT + 1
        with self.assertRaises(bench.BenchError):
            bench.parse_run(run)
        trace = valid_trace()
        run = find_run(trace, "cold", 0)
        run["http"][0]["host_start_ns"] = True
        with self.assertRaises(bench.BenchError):
            bench.parse_run(run)


class LiveHostTest(unittest.TestCase):
    def test_session_byte_accounting_counts_client_side_only(self):
        expected_initial = len(b"msh$ ")
        expected_op = len(b"echo hi\n") + len(b"OK\r\nmsh$ ")
        for cls in (bench._TelnetSession, bench._PtySession):
            sess = cls(delay_s=0.0)
            try:
                self.assertEqual(sess.bytes_total, expected_initial)
                base = sess.bytes_total
                sess.send_line(b"echo hi")
                sess.read_until_prompt()
                # Server echo writes are not counted again: exactly one TX +
                # one RX per operation, never double-counted reply bytes.
                self.assertEqual(sess.bytes_total - base, expected_op)
            finally:
                sess.close()

    def test_idle_probe_positive_dead_and_unsolicited(self):
        probe_bytes = (len(bench.IDLE_PROBE_LINE) + 1 +
                       len(b"OK\r\nmsh$ "))
        tel = bench._TelnetSession(delay_s=0.0)
        try:
            pr = tel.probe_idle(timeout_s=1.0)
            self.assertTrue(pr["ok"], pr["detail"])
            self.assertEqual(pr["bytes"], probe_bytes)
            self.assertEqual(pr["failures"], 0)
            # Unsolicited data on an idle channel is counted and fails.
            tel._srv.sendall(b"junk")
            bench.time.sleep(0.05)
            pr = tel.probe_idle(timeout_s=1.0)
            self.assertFalse(pr["ok"])
            self.assertGreater(pr["unsolicited_bytes"], 0)
            self.assertEqual(pr["failures"], 1)
        finally:
            tel.close()
        pty = bench._PtySession(delay_s=0.0)
        try:
            pr = pty.probe_idle(timeout_s=1.0)
            self.assertTrue(pr["ok"], pr["detail"])
            self.assertEqual(pr["bytes"], probe_bytes)
            self.assertEqual(pr["failures"], 0)
        finally:
            pty.close()
        # Killed sessions must fail closed.
        for cls in (bench._TelnetSession, bench._PtySession):
            dead = cls(delay_s=0.0)
            dead.close()
            pr = dead.probe_idle(timeout_s=0.5)
            self.assertFalse(pr["ok"])
            self.assertGreaterEqual(pr["failures"], 1)

    def test_live_killed_idle_channels_fail_report(self):
        orig_telnet = bench._TelnetSession.probe_idle

        def killed_telnet(self, *args, **kwargs):
            self.close()
            return orig_telnet(self, *args, **kwargs)

        with mock.patch.object(bench._TelnetSession, "probe_idle",
                               killed_telnet):
            r = bench.run_live(users_list=(0,), cache_states=("warm",),
                               ops_per_user=1, http_ops=1, fs_ops=1)
        self.assertFalse(r["pass"])
        run = r["runs"][0]
        self.assertEqual(run["workloads"]["idle_telnet"]["failures"], 1)
        self.assertFalse(run["workloads"]["idle_telnet"]["pass"])
        self.assertIn("idle_telnet: 1 failure(s)",
                      " ".join(run["failure_reasons"]))

        orig_pty = bench._PtySession.probe_idle

        def killed_pty(self, *args, **kwargs):
            self.close()
            return orig_pty(self, *args, **kwargs)

        with mock.patch.object(bench._PtySession, "probe_idle", killed_pty):
            r = bench.run_live(users_list=(0,), cache_states=("warm",),
                               ops_per_user=1, http_ops=1, fs_ops=1)
        self.assertFalse(r["pass"])
        run = r["runs"][0]
        self.assertEqual(run["workloads"]["idle_serial"]["failures"], 1)
        self.assertFalse(run["workloads"]["idle_serial"]["pass"])
        self.assertIn("idle_serial: 1 failure(s)",
                      " ".join(run["failure_reasons"]))

    def test_live_cold_cache_state_rejected(self):
        # LIVE-01 (A2-3427): --live fixture is written immediately before
        # traversal (page-cache hot) and typing/HTTP have no cold/warm
        # distinction, so "cold" must fail closed, never be labelled.
        for states in (("cold",), ("cold", "warm")):
            with self.assertRaises(bench.BenchError) as cm:
                bench.run_live(users_list=(0,), cache_states=states,
                               ops_per_user=1, http_ops=1, fs_ops=1)
            self.assertIn("cold", str(cm.exception))
            self.assertIn("not controlled", str(cm.exception))
        c = run_cli("--live", "--users", "0", "--cache-states", "cold",
                    "--live-http-ops", "1", "--live-fs-ops", "1", "--json",
                    timeout=30)
        self.assertEqual(c.returncode, 2)
        self.assertIn("error:", c.stderr)
        self.assertIn("cold", c.stderr)
        self.assertNotIn("Traceback", c.stderr)
        self.assertFalse(bench.SCRATCH_PARENT.exists() and
                         any(bench.SCRATCH_PARENT.iterdir()))

    def test_live_zero_and_one_user_warm(self):
        tmp_before = {p.name for p in Path("/tmp").iterdir()
                      if p.name.startswith("a2-2977")}
        r = bench.run_live(users_list=(0, 1), cache_states=("warm",),
                           ops_per_user=2, http_ops=2, fs_ops=1)
        self.assertEqual(r["schema"], bench.SCHEMA)
        self.assertEqual(r["mode"], "live")
        self.assertEqual(r["evidence_class"], "HOST_LIVE")
        self.assertEqual(r["users"], [0, 1])
        self.assertEqual(r["cache_states"], ["warm"])
        self.assertEqual(len(r["runs"]), 2)
        self.assertEqual(r["failure_count"], 0)
        self.assertTrue(r["pass"], r["failures"])
        self.assertIsNone(r["provenance"])
        self.assertEqual(set(r["by_cache_state"]), {"warm"})
        for run in r["runs"]:
            self.assertEqual(run["cache_state"], "warm")
            self.assertIn(run["users"], (0, 1))
            wl = run["workloads"]
            probe_bytes = (len(bench.IDLE_PROBE_LINE) + 1 +
                           len(b"OK\r\nmsh$ "))
            for name in ("idle_telnet", "idle_serial"):
                self.assertEqual(wl[name]["bytes"], probe_bytes)
                self.assertGreater(wl[name]["bytes_s"], 0)
                self.assertEqual(wl[name]["failures"], 0)
                self.assertTrue(wl[name]["pass"])
                self.assertGreater(wl[name]["window_s"], 0)
            self.assertEqual(wl["http"]["count"], 2)
            self.assertEqual(wl["http"]["failures"], 0)
            self.assertGreater(wl["http"]["bytes"], 0)
            self.assertGreater(wl["http"]["bytes_s"], 0)
            self.assertGreater(wl["http"]["p99_s"], 0)
            self.assertEqual(wl["fs"]["count"], 1)
            self.assertEqual(wl["fs"]["entries"], 16)
            self.assertEqual(wl["fs"]["bytes"], 4 * 4 * 256)
            self.assertGreater(wl["fs"]["bytes_s"], 0)
            if run["users"] == 0:
                self.assertEqual(wl["typing"]["n"], 0)
                self.assertEqual(wl["typing"]["per_user"], {})
                self.assertFalse(wl["typing"]["fairness"]["applicable"])
                self.assertTrue(wl["typing"]["fairness"]["fair"])
            else:
                self.assertEqual(wl["typing"]["n"], 2)
                self.assertEqual(wl["typing"]["per_user"]["0"]["n"], 2)
                expected_bytes = 2 * (len(b"echo tick-0-0\n") +
                                      len(b"OK\r\nmsh$ "))
                self.assertEqual(wl["typing"]["per_user"]["0"]["bytes"],
                                 expected_bytes)
                self.assertEqual(wl["typing"]["bytes"], expected_bytes)
                self.assertGreater(wl["typing"]["p99_s"], 0)
                self.assertTrue(wl["typing"]["fairness"]["applicable"])
                self.assertTrue(wl["typing"]["fairness"]["fair"])
            cpu = run["cpu"]
            self.assertEqual(cpu["source"], "host_process_cpu")
            self.assertEqual(cpu["boot_inclusive"]["scope"],
                             "boot_inclusive")
            self.assertIs(
                cpu["boot_inclusive"]["included_in_interval_metrics"], False)
            self.assertEqual(cpu["interval"]["scope"], "interval")
            self.assertIs(cpu["interval"]["excludes_boot_inclusive"], True)
            self.assertGreater(cpu["interval"]["window_s"], 0)
            self.assertGreaterEqual(cpu["interval"]["user_pct"], 0)
            self.assertGreaterEqual(cpu["interval"]["sys_pct"], 0)
        tmp_after = {p.name for p in Path("/tmp").iterdir()
                     if p.name.startswith("a2-2977")}
        self.assertEqual(tmp_before, tmp_after)
        self.assertFalse(bench.SCRATCH_PARENT.exists() and
                         any(bench.SCRATCH_PARENT.iterdir()))

    def test_live_four_users_structural(self):
        r = bench.run_live(users_list=(4,), cache_states=("warm",),
                           ops_per_user=1, http_ops=1, fs_ops=1)
        self.assertEqual(len(r["runs"]), 1)
        run = r["runs"][0]
        self.assertEqual(run["users"], 4)
        t = run["workloads"]["typing"]
        self.assertEqual(t["n"], 4)
        self.assertEqual(set(t["per_user"]), {"0", "1", "2", "3"})
        expected_bytes = len(b"echo tick-0-0\n") + len(b"OK\r\nmsh$ ")
        for uid in range(4):
            self.assertEqual(t["per_user"][str(uid)]["bytes"],
                             expected_bytes)
        self.assertEqual(t["bytes"], 4 * expected_bytes)
        self.assertEqual(run["topology"]["typing_transports"],
                         {"telnet": 1, "serial": 1, "local_vc": 2})
        self.assertFalse(bench.SCRATCH_PARENT.exists() and
                         any(bench.SCRATCH_PARENT.iterdir()))

    def test_live_cli_zero_users_and_cleanup(self):
        c = run_cli("--live", "--users", "0", "--cache-states", "warm",
                    "--live-http-ops", "1", "--live-fs-ops", "1", "--json",
                    timeout=30)
        self.assertEqual(c.returncode, 0, c.stderr)
        r = json.loads(c.stdout)
        self.assertEqual(r["mode"], "live")
        self.assertEqual(r["users"], [0])
        run = r["runs"][0]
        self.assertEqual(run["workloads"]["typing"]["n"], 0)
        self.assertEqual(run["workloads"]["http"]["count"], 1)
        self.assertEqual(run["workloads"]["fs"]["count"], 1)
        self.assertFalse(bench.SCRATCH_PARENT.exists() and
                         any(bench.SCRATCH_PARENT.iterdir()))


class WiringAndHygieneTest(unittest.TestCase):
    def test_wiring_doc_and_ast_hygiene(self):
        doc = DOC.read_text()
        self.assertEqual(ROOT, Path(__file__).resolve().parents[2])
        self.assertEqual(TEST_SELF, Path(__file__).resolve())
        self.assertEqual(TEST_SELF.parent, ROOT / "scripts" / "host-tests.d")
        top = TEST_SELF.read_text().splitlines()[:10]
        self.assertIn("# a2-host-only: yes", top)
        self.assertTrue(os.access(TEST_SELF, os.R_OK))
        self.assertIn("A2-2977", doc)
        self.assertIn("bench-workstation-concurrency.py", doc)
        self.assertIn(
            "scripts/host-tests.d/test-workstation-concurrency-bench-host.py",
            doc)
        self.assertIn("0/1/2/4", doc)
        self.assertIn("PROVENANCE", doc.upper())
        for token in ("cold", "warm", "boot_inclusive", "interval",
                      "fairness", "host_monotonic"):
            self.assertIn(token, doc)
        # EVID-01 (A2-3429): --live is warm-only (cold rejected
        # fail-closed); no doc claim may resurrect live cold runs.
        self.assertNotIn("bounded live 0/1/4-user cold/warm", doc)
        self.assertIn("bounded live 0/1/4-user warm-only", doc)
        source = TOOL.read_text()
        compile(source, str(TOOL), "exec")
        tree = ast.parse(source)
        stdlib = set(sys.stdlib_module_names) | {"__future__"}
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                for alias in node.names:
                    self.assertIn(alias.name.split(".")[0], stdlib)
            elif isinstance(node, ast.ImportFrom):
                if node.module:
                    self.assertIn(node.module.split(".")[0], stdlib)
        test_source = TEST_SELF.read_text()
        compile(test_source, str(TEST_SELF), "exec")
        self.assertEqual(bench.SCRATCH_PARENT,
                         ROOT / "build" / "bench-workstation-concurrency")
        self.assertTrue(os.access(TOOL, os.R_OK))


if __name__ == "__main__":
    unittest.main(verbosity=2)
