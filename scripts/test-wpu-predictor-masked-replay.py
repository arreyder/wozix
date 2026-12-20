#!/usr/bin/env python3
"""A2-1828 host unit tests for the masked-feature service-chain predictor
and A2-1631 replay oracle.

Plain and deterministic (no RNG, no guest, no ROMs, no MAME): feature-mask
enforcement (fail-closed negative vectors), the slot cost model, the
measured A2-1631 corpus reconstruction, all three strategies, cold start,
warm/primed anticipation, misprediction accounting, queue bounds and the
CLI.  Run from anywhere::

  python3 -I -B scripts/test-wpu-predictor-masked-replay.py
"""

import importlib.util
import json
import os
import shutil
import subprocess
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.join(HERE, "wpu-predictor-masked-replay.py")


def load():
    spec = importlib.util.spec_from_file_location("wpu_predictor_masked", MAIN)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


W = load()


def digest(obj):
    return json.dumps(obj, sort_keys=True)


def run_cli(*args):
    return subprocess.run([sys.executable, "-I", "-B", MAIN] + list(args),
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          universal_newlines=True)


class TestFeatureMask(unittest.TestCase):
    def test_observable_set_is_the_documented_six(self):
        self.assertEqual(len(W.OBSERVABLE_FEATURES), 6)
        for name in ("marker", "slot_submit", "slot_readback", "bus_read",
                     "bus_write", "service_history"):
            self.assertIn(name, W.OBSERVABLE_FEATURES)

    def test_forbidden_set_is_populated_and_cpu_only(self):
        self.assertGreaterEqual(len(W.FORBIDDEN_FEATURES), 6)
        for name in ("cpu_sync", "cpu_pc", "cpu_regs"):
            self.assertIn(name, W.FORBIDDEN_FEATURES)
        self.assertEqual(set(W.OBSERVABLE_FEATURES) & set(W.FORBIDDEN_FEATURES),
                         set())

    def test_check_feature_accepts_only_observable(self):
        for name in W.OBSERVABLE_FEATURES:
            self.assertEqual(W.check_feature(name), name)

    def test_check_feature_rejects_every_forbidden_name(self):
        for name in W.FORBIDDEN_FEATURES:
            with self.assertRaises(W.FeatureMaskError, msg=name):
                W.check_feature(name)

    def test_check_feature_rejects_unknown_name_fail_closed(self):
        for name in ("cpu_tube", "snoop_pc", "irq_guess", ""):
            with self.assertRaises(W.FeatureMaskError, msg=name):
                W.check_feature(name)

    def test_event_constructor_masks(self):
        for name in ("cpu_sync", "cpu_pc", "nonsense"):
            with self.assertRaises(W.FeatureMaskError, msg=name):
                W.ObservableEvent(name, ("X",))
        ev = W.ObservableEvent("marker", ("RUN", "toolA"))
        self.assertEqual(ev.kind, "marker")

    def test_event_observe_rechecks_tampered_kind(self):
        ev = W.ObservableEvent("marker", ("RUN", "toolA"))
        ev.kind = "cpu_pc"                      # tamper behind the API
        with self.assertRaises(W.FeatureMaskError):
            ev.observe(W.Predictor())

    def test_predictor_observe_rechecks_kind(self):
        pred = W.Predictor()
        ev = W.ObservableEvent("marker", ("RUN", "toolA"))
        ev.kind = "cpu_regs"
        with self.assertRaises(W.FeatureMaskError):
            pred.observe(ev)

    def test_step_constructor_masks(self):
        for name in ("cpu_pc", "cpu_sync", "unknown_kind"):
            with self.assertRaises(W.FeatureMaskError, msg=name):
                W.Step(name, ("X",))
        W.Step("marker", ("X",))

    def test_corpus_steps_are_all_observable(self):
        for wl in W.build_corpus():
            for st in wl.steps:
                self.assertIn(st.kind, W.OBSERVABLE_FEATURES,
                              "%s %s" % (wl.tool, st.symbol))

    def test_no_forbidden_feature_name_is_a_symbol_or_service(self):
        forbidden = set(W.FORBIDDEN_FEATURES)
        for wl in W.build_corpus():
            for st in wl.steps:
                self.assertNotIn("cpu", " ".join(map(str, st.symbol)).lower())
                self.assertNotIn(st.service, forbidden)

    def test_masked_event_carries_observable_payload(self):
        ev = W.ObservableEvent("bus_read", ("READ", "f"),
                               service="read", content="f", size=10)
        self.assertTrue(ev.is_demand)
        self.assertEqual(ev.to_json()["service"], "read")
        self.assertFalse(W.ObservableEvent("marker", ("RUN", "t")).is_demand)


class TestModelConstants(unittest.TestCase):
    def test_documented_costs(self):
        self.assertEqual(W.MODEL["submit_cycles"], 50)
        self.assertEqual(W.MODEL["readback_cycles"], 70)
        self.assertEqual(W.MODEL["spec_submit_cycles"], 10)
        self.assertEqual(W.MODEL["queue_depth"], 8)

    def test_service_rates(self):
        self.assertEqual(W.SERVICES["crc32"]["sw_per_b"], 20.0)
        self.assertEqual(W.SERVICES["sha256"]["sw_per_b"], 64.0)
        self.assertEqual(W.SERVICES["crc32"]["serve_setup"], 200)
        self.assertEqual(W.SERVICES["crc32"]["serve_per_b"], 6.0)
        self.assertEqual(W.SERVICES["sha256"]["serve_per_b"], 11.5)
        self.assertEqual(W.SERVICES["copy"]["serve_per_b"], 2.06)
        self.assertEqual(W.SERVICES["copy"]["serve_setup"], 131)
        self.assertEqual(W.SERVICES["read"]["serve_setup"], 200)

    def test_cost_arithmetic(self):
        self.assertAlmostEqual(W.serve_cycles("crc32", 512), 200 + 6.0 * 512)
        self.assertAlmostEqual(W.serve_cycles("crc32", 512, 0.5),
                               0.5 * (200 + 6.0 * 512))
        self.assertAlmostEqual(W.serve_cycles("copy", 4096),
                               131 + 2.06 * 4096)
        self.assertAlmostEqual(W.exec_cycles("crc32", 4096), 8192.0)
        self.assertAlmostEqual(W.exec_cycles("sha256", 4096), 16384.0)
        self.assertAlmostEqual(W.sw_cycles("crc32", 1528), 20.0 * 1528)
        self.assertAlmostEqual(W.sw_cycles("sha256", 4096), 64.0 * 4096)
        self.assertAlmostEqual(W.sw_cycles("copy", 100), 15.0 * 100 + 177.0)

    def test_digest_services_are_precomputable(self):
        for svc in W.Predictor.DIGEST_SERVICES:
            self.assertIn(svc, W.SERVICES)


class TestCorpus(unittest.TestCase):
    def test_measured_window_totals_are_pinned(self):
        expected = {
            "rgrep": 14532551, "bsort": 11188553, "awk": 14473542,
            "tar-cf": 11515767, "tar-tf": 10310340,
            "sha256sum": 24542542, "cksum": 12321516, "lsx": 10078675,
            "df": 5134145, "diff": 3489164,
        }
        got = {w[0]: w[2] for w in W.WINDOWS}
        self.assertEqual(got, expected)

    def test_corpus_totals(self):
        self.assertEqual(W.CORPUS_TOTAL, 117586795)
        self.assertEqual(W.A2_1631_SEVEN_WINDOW_TOTAL, 98884811)
        seven = sum(w[2] for w in W.WINDOWS[:7])
        self.assertEqual(seven, W.A2_1631_SEVEN_WINDOW_TOTAL)

    def test_ten_windows_in_measured_order(self):
        tools = [w[0] for w in W.WINDOWS]
        self.assertEqual(tools, ["rgrep", "bsort", "awk", "tar-cf", "tar-tf",
                                 "sha256sum", "cksum", "lsx", "df", "diff"])
        self.assertEqual(len(set(tools)), len(tools))

    def test_every_window_has_provenance(self):
        for tool, cmd, _, prov in W.WINDOWS:
            self.assertTrue(prov.startswith("A2-1631") or
                            prov.startswith("A2-1618"), prov)
            self.assertTrue(cmd)

    def test_baseline_reconstructs_every_measured_window(self):
        for wl in W.build_corpus():
            self.assertAlmostEqual(W.baseline_cycles(wl), wl.measured,
                                   delta=1e-6, msg=wl.tool)

    def test_budget_shares_and_budgets(self):
        for wl in W.build_corpus():
            read_share, copy_share = W.BUDGET_SHARES[wl.tool]
            self.assertLessEqual(read_share + copy_share, 1.0)
            self.assertGreaterEqual(wl.guest_only, 0.0, wl.tool)
            read_bytes = sum(s.size for s in wl.steps if s.service == "read")
            if read_bytes:
                self.assertAlmostEqual(wl.read_cpu, read_share * wl.measured,
                                       delta=1e-6)
                self.assertAlmostEqual(
                    sum(s.cycles for s in wl.steps if s.service == "read"),
                    wl.read_cpu, delta=1e-6)
            else:
                self.assertEqual(wl.read_cpu, 0.0)
            copy_bytes = sum(s.size for s in wl.steps if s.service == "copy")
            if copy_bytes:
                self.assertAlmostEqual(wl.copy_cpu, copy_share * wl.measured,
                                       delta=1e-6)

    def test_measured_fixture_sizes(self):
        self.assertEqual(W.CONTENT_SIZES[W.W64], 1528)
        self.assertEqual(W.CONTENT_SIZES[W.R512], 512)
        self.assertEqual(W.CONTENT_SIZES[W.R4K], 4096)
        self.assertEqual(W.W3TAR_BYTES, 512 + 512 + 1528)

    def test_demand_inventory(self):
        per = {}
        total = 0
        for wl in W.build_corpus():
            n = len([s for s in wl.steps if s.is_demand])
            per[wl.tool] = n
            total += n
        self.assertEqual(total, 21)
        self.assertEqual(per, {"rgrep": 1, "bsort": 1, "awk": 1, "tar-cf": 3,
                               "tar-tf": 2, "sha256sum": 4, "cksum": 6,
                               "lsx": 1, "df": 0, "diff": 2})

    def test_service_inventory(self):
        kinds = {}
        for wl in W.build_corpus():
            for st in wl.steps:
                if st.service:
                    kinds[st.service] = kinds.get(st.service, 0) + 1
        self.assertEqual(kinds, {"read": 13, "copy": 2, "crc32": 4,
                                 "sha256": 2})

    def test_corpus_build_is_deterministic(self):
        a = [digest([s.to_json() for s in wl.steps])
             for wl in W.build_corpus()]
        b = [digest([s.to_json() for s in wl.steps])
             for wl in W.build_corpus()]
        self.assertEqual(a, b)

    def test_guest_only_is_placed_after_the_chain(self):
        for wl in W.build_corpus():
            self.assertEqual(wl.steps[-1].symbol, ("GUEST", "guest-only work"))
            self.assertAlmostEqual(wl.steps[-1].cycles, wl.guest_only,
                                   delta=1e-6, msg=wl.tool)


class TestStrategies(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.workloads = W.build_corpus()

    def summary(self, cls, rounds=1, **kw):
        st = W.replay_one(cls, self.workloads, rounds, **kw)
        return st, W.summarize(st, self.workloads, rounds)

    def test_reactive_cold(self):
        st, r = self.summary(W.Reactive)
        self.assertAlmostEqual(r["net_saved"], r["baseline"] - r["guest"],
                               delta=1e-3)
        self.assertGreater(r["net_saved"], 0)
        self.assertEqual(r["ready"], 0)
        self.assertEqual(r["ready_pct"], 0.0)
        self.assertEqual(r["hits"], 0)
        self.assertEqual(r["demands"], 21)
        self.assertEqual(r["speculations"], 0)
        self.assertEqual(r["mispredicts"], 0)

    def test_reactive_saves_on_copy_and_digest_only(self):
        _, r = self.summary(W.Reactive)
        saved = {x["tool"]: x["saved"] for x in r["per_workload"]}
        for tool in ("rgrep", "bsort", "awk", "lsx", "df", "diff"):
            self.assertEqual(saved[tool], 0.0, tool)
        for tool in ("tar-cf", "tar-tf", "sha256sum", "cksum"):
            self.assertGreater(saved[tool], 0.0, tool)

    def test_memo_cold_serves_shadow_reads(self):
        st, r = self.summary(W.Memo)
        self.assertEqual(r["speculations"], 0)
        self.assertGreater(r["hits"], 0)
        self.assertEqual(r["demands"], 21)
        self.assertAlmostEqual(r["net_saved"], r["baseline"] - r["guest"])
        # every saved cycle is accounted by kind
        self.assertAlmostEqual(sum(r["saved_by_kind"].values()),
                               r["net_saved"], delta=1e-6)

    def test_memo_zero_benefit_workload(self):
        _, r = self.summary(W.Memo)
        saved = {x["tool"]: x["saved"] for x in r["per_workload"]}
        self.assertEqual(saved["df"], 0.0)
        self.assertEqual(saved["rgrep"], 0.0)     # first read, no reuse
        self.assertGreater(saved["awk"], 0.0)     # second read of w64.txt

    def test_predictor_cold_start_has_no_speculation(self):
        st, r = self.summary(W.Predictor)
        self.assertEqual(r["speculations"], 0)
        self.assertEqual(r["mispredicts"], 0)
        self.assertEqual(r["wasted"], 0.0)
        self.assertEqual(r["ready"], r["hits"])

    def test_predictor_primed_anticipates_digests(self):
        st, r = self.summary(W.Predictor, prime=1)
        self.assertEqual(r["speculations"], 6)
        self.assertGreater(r["hits"], 8)
        self.assertEqual(r["mispredicts"], 0)
        self.assertEqual(r["late"], 0)
        self.assertAlmostEqual(r["ready_pct"],
                               100.0 * r["ready"] / r["demands"], delta=1e-3)
        self.assertGreater(r["ready_pct"], 60.0)

    def test_predictor_accounting_identity_with_speculation(self):
        st, r = self.summary(W.Predictor, prime=1)
        expect = (sum(r["saved_by_kind"].values())
                  - W.MODEL["spec_submit_cycles"] * r["speculations"])
        self.assertAlmostEqual(r["net_saved"], expect, delta=1e-6)

    def test_predictor_beats_memo_with_warm_table(self):
        _, memo = self.summary(W.Memo)
        _, pred = self.summary(W.Predictor, prime=1)
        self.assertGreater(pred["net_saved"], memo["net_saved"])
        self.assertGreater(pred["ready_pct"], memo["ready_pct"])

    def test_predictor_learning_across_rounds(self):
        _, r1 = self.summary(W.Predictor, rounds=1)
        _, r2 = self.summary(W.Predictor, rounds=2)
        self.assertEqual(r1["speculations"], 0)
        self.assertEqual(r2["speculations"], 6)
        _, r3 = self.summary(W.Predictor, rounds=3)
        self.assertEqual(r3["speculations"], 12)
        self.assertGreater(r3["net_saved"], r2["net_saved"])

    def test_predictor_lookahead_bounds(self):
        st1 = W.replay_one(W.Predictor, self.workloads, 1, prime=1, lookahead=1)
        r1 = W.summarize(st1, self.workloads, 1)
        st10 = W.replay_one(W.Predictor, self.workloads, 1, prime=1,
                            lookahead=10)
        r10 = W.summarize(st10, self.workloads, 1)
        self.assertLessEqual(r1["speculations"], r10["speculations"])
        self.assertEqual(r10["speculations"], 6)
        self.assertGreaterEqual(r10["ready_pct"], r1["ready_pct"])

    def test_predictor_learn_off_disables_prediction(self):
        st = W.replay_one(W.Predictor, self.workloads, 2, learn=False)
        r = W.summarize(st, self.workloads, 2)
        self.assertEqual(r["speculations"], 0)
        self.assertEqual(r["mispredicts"], 0)

    def test_predictor_theta_above_one_disables_prediction(self):
        st = W.replay_one(W.Predictor, self.workloads, 1, prime=1, theta=1.1)
        r = W.summarize(st, self.workloads, 1)
        self.assertEqual(r["speculations"], 0)

    def test_all_strategies_never_lose_cycles(self):
        for cls in (W.Reactive, W.Memo, W.Predictor):
            for kw in ({}, {"prime": 1}):
                if cls is not W.Predictor and kw:
                    continue
                st = W.replay_one(cls, self.workloads, 2, **kw)
                r = W.summarize(st, self.workloads, 2)
                self.assertGreaterEqual(r["net_saved"], 0.0, cls.name)
                self.assertLessEqual(r["guest"], r["baseline"])

    def test_zero_benefit_workload_all_strategies(self):
        for cls in (W.Reactive, W.Memo, W.Predictor):
            st = W.replay_one(cls, self.workloads, 1, prime=1) \
                if cls is W.Predictor else W.replay_one(cls, self.workloads, 1)
            saved = {x["tool"]: x["saved"] for x in st.per_workload}
            self.assertEqual(saved["df"], 0.0, cls.name)

    def test_determinism_of_every_strategy(self):
        for cls in (W.Reactive, W.Memo, W.Predictor):
            kw = {"prime": 1} if cls is W.Predictor else {}
            a = W.summarize(W.replay_one(cls, self.workloads, 2, **kw),
                            self.workloads, 2)
            b = W.summarize(W.replay_one(cls, self.workloads, 2, **kw),
                            self.workloads, 2)
            self.assertEqual(digest(a), digest(b), cls.name)

    def test_memo_capacity_evicts_oldest(self):
        st = W.Memo(capacity=2)
        st._insert(("crc32", "a", 1))
        st._insert(("crc32", "b", 1))
        st._insert(("crc32", "c", 1))
        self.assertEqual(len(st.results), 2)
        self.assertNotIn(("crc32", "a", 1), st.results)
        self.assertIn(("crc32", "c", 1), st.results)

    def test_predictor_queue_depth_is_bounded(self):
        st = W.Predictor()
        made = 0
        for i in range(W.MODEL["queue_depth"] + 3):
            if st._new_speculation("crc32", "f%d" % i, 64, None):
                made += 1
        self.assertEqual(made, W.MODEL["queue_depth"])
        self.assertEqual(st.refused, 3)
        self.assertEqual(len(st.pending), W.MODEL["queue_depth"])


def syn_chain(tool, service, size=100, read_cycles=100000):
    """A minimal synthetic service chain for misprediction tests."""
    w = W.Workload(tool, "synthetic", 200000, "test")
    w.steps = [
        W.Step("marker", ("RUN", tool)),
        W.Step("marker", ("OPEN", "X"), content="X"),
        W.Step("bus_read", ("READ", "X"), content="X", service="read",
               size=size, cycles=read_cycles),
        W.Step("marker", ("DEMAND", service, "X"), content="X",
               service=service, size=size, cycles=W.sw_cycles(service, size)),
        W.Step("marker", ("CLOSE", "X"), content="X"),
    ]
    w.guest_only = w.measured - read_cycles - W.sw_cycles(service, size)
    w.steps.append(W.Step("marker", ("GUEST", "tail"), cycles=w.guest_only))
    return w


class TestMisprediction(unittest.TestCase):
    def test_drifted_chain_mispredicts_and_pays(self):
        clean = [syn_chain("toolA", "crc32")]
        drift = [syn_chain("toolA", "sha256")]
        st = W.Predictor()
        st.prime(clean, 1)
        st.hist = []
        for wl in drift:
            st.begin_workload(wl)
            for step in wl.steps:
                ev = W.ObservableEvent(step.kind, step.symbol, t=st.t,
                                       service=step.service,
                                       content=step.content, size=step.size)
                st.observe(ev)
                if step.service == "read":
                    W.begin_stream(st, step.content, st.t)
                if step.is_demand:
                    st.handle(step)
                else:
                    st.charge(step.cycles)
                if step.content and step.kind in ("bus_read", "bus_write"):
                    st.shadow.add(step.content)
                W.settle_pending(st, st.t)
            W.flush_pending(st)
            st.end_workload(0)
        self.assertEqual(st.speculations, 1)
        self.assertEqual(st.mispredicts, 1)
        self.assertAlmostEqual(st.wasted, W.MODEL["spec_submit_cycles"])
        self.assertEqual(st.hits, 0)
        # guest-only tail + read + spec marker + reactive sha256 fallback
        expect = (93600 + 100000 + W.MODEL["spec_submit_cycles"]
                  + W.MODEL["submit_cycles"]
                  + W.serve_cycles("sha256", 100)
                  + W.exec_cycles("sha256", 100)
                  + W.MODEL["readback_cycles"])
        self.assertAlmostEqual(st.guest_cycles, expect, delta=1e-6)

    def test_matching_chain_is_ready_and_cheaper(self):
        clean = [syn_chain("toolA", "crc32")]
        st = W.Predictor()
        st.prime(clean, 1)
        st.hist = []
        for wl in clean:
            st.begin_workload(wl)
            for step in wl.steps:
                ev = W.ObservableEvent(step.kind, step.symbol, t=st.t,
                                       service=step.service,
                                       content=step.content, size=step.size)
                st.observe(ev)
                if step.service == "read":
                    W.begin_stream(st, step.content, st.t)
                if step.is_demand:
                    st.handle(step)
                else:
                    st.charge(step.cycles)
                if step.content and step.kind in ("bus_read", "bus_write"):
                    st.shadow.add(step.content)
                W.settle_pending(st, st.t)
            W.flush_pending(st)
            st.end_workload(0)
        self.assertEqual(st.speculations, 1)
        self.assertEqual(st.mispredicts, 0)
        self.assertEqual(st.hits, 1)
        # guest-only tail + read + ready spec submit + readback
        self.assertAlmostEqual(st.guest_cycles,
                               98000 + 100000
                               + W.MODEL["spec_submit_cycles"]
                               + W.MODEL["readback_cycles"], delta=1e-6)

    def test_chain_scoped_table_does_not_leak_between_tools(self):
        st = W.Predictor()
        st.prime([syn_chain("toolA", "crc32")], 1)
        wb = syn_chain("toolB", "crc32")
        st.hist = []
        begun = False
        for step in wb.steps:
            if not begun:
                st.begin_workload(wb)
                begun = True
            ev = W.ObservableEvent(step.kind, step.symbol, t=st.t,
                                   service=step.service,
                                   content=step.content, size=step.size)
            st.observe(ev)
            if step.service == "read":
                W.begin_stream(st, step.content, st.t)
            if step.is_demand:
                st.handle(step)
            else:
                st.charge(step.cycles)
            if step.content and step.kind in ("bus_read", "bus_write"):
                st.shadow.add(step.content)
            W.settle_pending(st, st.t)
        W.flush_pending(st)
        # toolB's chain was never learned: nothing may be speculated
        self.assertEqual(st.speculations, 0)


class TestCLI(unittest.TestCase):
    def test_list(self):
        p = run_cli("--list")
        self.assertEqual(p.returncode, 0)
        lines = [l for l in p.stdout.strip().split("\n") if l]
        self.assertEqual(len(lines), 10)
        self.assertIn("sha256sum", p.stdout)
        self.assertIn("A2-1631 w5", p.stdout)

    def test_help(self):
        p = run_cli("--help")
        self.assertEqual(p.returncode, 0)
        self.assertIn("masked", p.stdout.lower())

    def test_replay_json(self):
        p = run_cli("--replay", "--json", "--prime", "1")
        self.assertEqual(p.returncode, 0)
        data = json.loads(p.stdout)
        self.assertEqual(data["corpus_total"], W.CORPUS_TOTAL)
        self.assertEqual(data["rounds"], 1)
        self.assertEqual(data["prime"], 1)
        names = [r["strategy"] for r in data["results"]]
        self.assertEqual(names, ["reactive", "memo", "predictor"])
        for r in data["results"]:
            self.assertAlmostEqual(r["net_saved"],
                                   r["baseline"] - r["guest"], delta=1e-6)
            self.assertEqual(len(r["per_workload"]), 10)

    def test_strategy_filter(self):
        p = run_cli("--replay", "--json", "--strategy", "memo")
        data = json.loads(p.stdout)
        self.assertEqual([r["strategy"] for r in data["results"]], ["memo"])

    def test_rounds_scale_baseline(self):
        p = run_cli("--replay", "--json", "--rounds", "2")
        data = json.loads(p.stdout)
        for r in data["results"]:
            self.assertEqual(r["baseline"], 2 * W.CORPUS_TOTAL)

    def test_sensitivity(self):
        p = run_cli("--sensitivity")
        self.assertEqual(p.returncode, 0)
        self.assertIn("break-even sensitivity", p.stdout)
        self.assertIn("chain drift", p.stdout)
        self.assertIn("predictor", p.stdout)

    def test_replay_deterministic_x2(self):
        a = run_cli("--replay", "--json", "--prime", "1", "--rounds", "2")
        b = run_cli("--replay", "--json", "--prime", "1", "--rounds", "2")
        self.assertEqual(a.returncode, 0)
        self.assertEqual(b.returncode, 0)
        self.assertEqual(a.stdout, b.stdout)


class TestHeldOutCorpus(unittest.TestCase):
    def test_families_and_splits_are_pinned(self):
        self.assertEqual(W.HELDOUT_FAMILIES,
                         ("http-get", "vfs-walk", "svc-mix", "burst-mix"))
        self.assertEqual(W.HELDOUT_SPLITS, ("train", "eval"))

    def test_split_content_ids_are_disjoint(self):
        for fam in W.HELDOUT_FAMILIES:
            tr = {s.content for s in W.build_heldout(fam, "train").steps
                  if s.content}
            ev = {s.content for s in W.build_heldout(fam, "eval").steps
                  if s.content}
            self.assertTrue(tr, fam)
            self.assertEqual(tr & ev, set(), fam)

    def test_heldout_scopes_are_disjoint_from_the_measured_corpus(self):
        training = {w[0] for w in W.WINDOWS}
        runs = set()
        for fam in W.HELDOUT_FAMILIES:
            self.assertNotIn(fam, training, fam)
            for step in W.build_heldout(fam, "train").steps:
                if step.kind == "marker" and step.symbol[0] == "RUN":
                    runs.add(step.symbol[1])
        self.assertEqual(runs, set(W.HELDOUT_FAMILIES))

    def test_measured_equals_baseline(self):
        for fam in W.HELDOUT_FAMILIES:
            for split in W.HELDOUT_SPLITS:
                wl = W.build_heldout(fam, split)
                self.assertAlmostEqual(W.baseline_cycles(wl), wl.measured,
                                       delta=1e-6, msg=("%s/%s" % (fam, split)))

    def test_roles_are_shared_across_splits(self):
        for fam in W.HELDOUT_FAMILIES:
            tr = {s.role for s in W.build_heldout(fam, "train").steps
                  if s.role}
            ev = {s.role for s in W.build_heldout(fam, "eval").steps
                  if s.role}
            self.assertTrue(tr, fam)
            self.assertEqual(tr, ev, fam)

    def test_traces_carry_observable_slot_submits(self):
        expect = {"http-get": 6, "vfs-walk": 6, "svc-mix": 3,
                  "burst-mix": 24}
        for fam in W.HELDOUT_FAMILIES:
            subs = [s for s in W.build_heldout(fam, "eval").steps
                    if s.kind == "slot_submit"]
            self.assertEqual(len(subs), expect[fam], fam)
            self.assertTrue(all(s.size for s in subs), fam)

    def test_svc_mix_service_pattern(self):
        self.assertEqual(W.SVC_MIX_SERVICES["train"],
                         ("crc32", "crc32", "sha256"))
        self.assertEqual(W.SVC_MIX_SERVICES["eval"],
                         ("sha256", "crc32", "sha256"))

    def test_content_ids_helper_covers_both_splits(self):
        for fam in W.HELDOUT_FAMILIES:
            ids = W.heldout_content_ids(fam)
            for split in W.HELDOUT_SPLITS:
                ids_wl = {s.content
                          for s in W.build_heldout(fam, split).steps
                          if s.content}
                self.assertTrue(ids_wl <= ids, fam)

    def test_heldout_build_is_deterministic(self):
        for fam in W.HELDOUT_FAMILIES:
            a = digest([s.to_json()
                        for s in W.build_heldout(fam, "eval").steps])
            b = digest([s.to_json()
                        for s in W.build_heldout(fam, "eval").steps])
            self.assertEqual(a, b, fam)


def _heldout_eval(fam, abstraction="role", mode="hints", prime=True,
                  topk=1, theta=0.6, adversary=None):
    train = W.build_heldout(fam, "train")
    ev = W.build_heldout(fam, "eval")
    st = W.replay_one(W.Predictor, [ev], 1, prime=(1 if prime else 0),
                      prime_workloads=[train] if prime else None,
                      mode=mode, topk=topk, theta=theta,
                      adversary=adversary, abstraction=abstraction,
                      spec_services=W.Predictor.SPECULATABLE_SERVICES)
    return W.summarize(st, [ev], 1)


class TestRoleAbstraction(unittest.TestCase):
    def test_role_abstraction_generalizes_within_family(self):
        for fam in ("http-get", "vfs-walk"):
            r = _heldout_eval(fam, "role")
            self.assertEqual(r["speculations"], 6, fam)
            self.assertEqual(r["accepted"], 6, fam)
            self.assertEqual(r["mispredicts"], 0, fam)
            self.assertEqual(sum(r["refused_validation"].values()), 0, fam)

    def test_concrete_ids_do_not_transfer(self):
        for fam in ("http-get", "vfs-walk"):
            r = _heldout_eval(fam, "concrete")
            self.assertEqual(r["accepted"], 0, fam)
            self.assertLessEqual(r["speculations"], 1, fam)

    def test_no_cross_family_or_corpus_transfer(self):
        # priming on a source that shares no content and no scope must leave
        # only the online within-workload learning, i.e. the cold run
        corpus = W.build_corpus()
        for fam in W.HELDOUT_FAMILIES:
            ev = W.build_heldout(fam, "eval")
            cold = _heldout_eval(fam, "role", prime=False)
            other = [f for f in W.HELDOUT_FAMILIES if f != fam][0]
            for src in ([W.build_heldout(other, "train")], corpus):
                st = W.replay_one(W.Predictor, [ev], 1, prime=1,
                                  prime_workloads=src, mode="hints",
                                  abstraction="role",
                                  spec_services=W.Predictor
                                  .SPECULATABLE_SERVICES)
                r = W.summarize(st, [ev], 1)
                self.assertEqual(
                    (r["speculations"], r["accepted"], r["mispredicts"]),
                    (cold["speculations"], cold["accepted"],
                     cold["mispredicts"]), fam)

    def test_observation_mode_sees_only_physical_traffic(self):
        kinds = []
        orig = W.Predictor._visible

        def spy(self, step):
            visible = orig(self, step)
            if visible:
                kinds.append(step.kind)
            return visible

        W.Predictor._visible = spy
        try:
            W.replay_one(W.Predictor,
                         [W.build_heldout("http-get", "eval")], 1,
                         mode="observation", abstraction="role",
                         spec_services=W.Predictor.SPECULATABLE_SERVICES)
        finally:
            W.Predictor._visible = orig
        self.assertNotIn("marker", kinds)
        self.assertNotIn("service_history", kinds)
        self.assertTrue(set(kinds) <= set(W.OBSERVATION_FEATURES))

    def test_observation_still_predicts_visible_chains(self):
        for fam in ("http-get", "vfs-walk"):
            r = _heldout_eval(fam, "role", mode="observation")
            self.assertEqual(r["accepted"], 6, fam)
            self.assertEqual(r["mispredicts"], 0, fam)

    def test_observation_table_has_no_semantic_markers(self):
        ev = W.build_heldout("http-get", "eval")
        st = W.replay_one(W.Predictor, [ev], 1, mode="observation",
                          abstraction="role",
                          spec_services=W.Predictor.SPECULATABLE_SERVICES)
        banned = ("RUN", "OPEN", "CLOSE", "GUEST")
        for (scope, order), tbl in st.table.items():
            for ctx, dist in tbl.items():
                for sym in list(ctx) + list(dist):
                    if sym:
                        self.assertNotIn(sym[0], banned, sym)
        for sym in st.hist:
            self.assertNotIn(sym[0], banned, sym)
        self.assertTrue(st.table)


class TestTopKAndConfidence(unittest.TestCase):
    def test_topk_recovers_the_minority_stage(self):
        k1 = _heldout_eval("svc-mix", topk=1, theta=0.6)
        k2 = _heldout_eval("svc-mix", topk=2, theta=0.3)
        self.assertEqual(k1["accepted"], 0)
        self.assertGreaterEqual(k2["accepted"], 2)
        self.assertGreater(k2["net_saved"], k1["net_saved"])
        self.assertGreaterEqual(k2["mispredicts"], 1)

    def test_confidence_threshold_is_monotone(self):
        lo = _heldout_eval("svc-mix", topk=1, theta=0.3)
        hi = _heldout_eval("svc-mix", topk=1, theta=0.9)
        self.assertGreaterEqual(lo["speculations"], hi["speculations"])
        self.assertEqual(hi["speculations"], 4)

    def test_default_topk_is_one(self):
        self.assertEqual(W.Predictor().topk, 1)
        self.assertEqual(W.Predictor().spec_services,
                         W.Predictor.DIGEST_SERVICES)

    def test_ranked_symbols_respects_k_and_theta(self):
        st = W.Predictor()
        st.scope = "s"
        st.theta = 0.0
        st.table[("s", 1)] = {(("A",),): {("X",): 3, ("Y",): 2,
                                              ("Z",): 1}}
        self.assertEqual(st._ranked_symbols([("A",)], 3),
                         [("X",), ("Y",), ("Z",)])
        st.theta = 0.3
        self.assertEqual(st._ranked_symbols([("A",)], 3), [("X",), ("Y",)])
        st.theta = 0.5
        self.assertEqual(st._ranked_symbols([("A",)], 3), [("X",)])
        self.assertEqual(st._ranked_symbols([("A",)], 1), [("X",)])

    def test_queue_bound_with_topk(self):
        st = W.Predictor(topk=4)
        for i in range(W.MODEL["queue_depth"] + 2):
            st._new_speculation("crc32", "f%d" % i, 64, None)
        self.assertEqual(len(st.pending), W.MODEL["queue_depth"])


class TestValidationContract(unittest.TestCase):
    def test_result_key_is_context_sensitive(self):
        self.assertEqual(W.result_key("crc32", "x", 4), ("crc32", "x", 4))
        self.assertEqual(W.result_key("crc32", "x", 4, "A"),
                         ("crc32", "x", 4, "A"))
        self.assertNotEqual(W.result_key("crc32", "x", 4, "A"),
                            W.result_key("crc32", "x", 4, "B"))

    def test_validate_ticket_classes(self):
        spec = W.Speculation(("crc32", "x", 64, "A"), "crc32", "x", 64,
                             context="A", owner="wpu0", generation=2)
        self.assertEqual(
            W.validate_ticket(spec, "crc32", "x", 64, "A", 2, "wpu0"),
            (True, None))
        self.assertEqual(
            W.validate_ticket(spec, "crc32", "y", 64, "A", 2, "wpu0"),
            (False, "identity"))
        self.assertEqual(
            W.validate_ticket(spec, "crc32", "x", 64, "B", 2, "wpu0"),
            (False, "identity"))
        self.assertEqual(
            W.validate_ticket(spec, "crc32", "x", 64, "A", 2, "cogs0"),
            (False, "owner"))
        self.assertEqual(
            W.validate_ticket(spec, "crc32", "x", 64, "A", 3, "wpu0"),
            (False, "generation"))

    def test_owner_map(self):
        self.assertEqual(W.OWNER_BY_SERVICE["crc32"], "wpu0")
        self.assertEqual(W.OWNER_BY_SERVICE["sha256"], "cogs0")
        self.assertEqual(W.OWNER_BY_SERVICE["copy"], "dma0")

    def test_run_validation_poison_classes(self):
        rows = {r["adversary"]: r for r in W.run_validation()}
        self.assertGreater(rows[None]["accepted"], 0)
        for adv in ("wrong_owner", "wrong_identity", "stale", "all"):
            self.assertEqual(rows[adv]["accepted"], 0, adv)
            self.assertGreater(rows[adv]["speculations"], 0, adv)
        self.assertGreater(rows["wrong_owner"]["refused_validation"]["owner"],
                           0)
        self.assertGreater(rows["stale"]
                           ["refused_validation"]["generation"], 0)
        self.assertGreater(rows["all"]["refused_validation"]["owner"], 0)

    def test_validation_is_confidence_independent(self):
        train = W.build_heldout("http-get", "train")
        ev = W.build_heldout("http-get", "eval")
        for adv, honest in ((None, True), ("stale", False),
                            ("wrong_owner", False),
                            ("wrong_identity", False)):
            st = W.replay_one(W.Predictor, [ev], 1, prime=1,
                              prime_workloads=[train], mode="hints", topk=4,
                              theta=0.0, adversary=adv, abstraction="role",
                              spec_services=W.Predictor
                              .SPECULATABLE_SERVICES)
            r = W.summarize(st, [ev], 1)
            if honest:
                self.assertGreater(r["accepted"], 0)
            else:
                self.assertEqual(r["accepted"], 0, adv)

    def test_context_sensitive_memoization(self):
        w = W.Workload("ctx-memo", "synthetic", 0, "test")
        for ctx in ("A", "B", "A"):
            w.steps.append(W.Step("marker", ("DEMAND", "crc32", "x"),
                                  content="x", service="crc32", size=64,
                                  cycles=W.sw_cycles("crc32", 64),
                                  context=ctx))
        w.measured = W.baseline_cycles(w)
        st = W.replay_one(W.Memo, [w], 1)
        # A first use (miss), B is a *different* result (miss), A repeats (hit)
        self.assertEqual(st.hits, 1)
        self.assertEqual(st.misses, 2)

    def test_stale_generation_from_a_real_write(self):
        def chain(with_write):
            w = W.Workload("stale-probe", "synthetic", 0, "test")
            w.steps = [
                W.Step("marker", ("RUN", "stale-probe")),
                W.Step("bus_read", ("READ", "X"), content="X",
                       service="read", size=64, cycles=100000),
            ]
            if with_write:
                w.steps.append(W.Step("bus_write", ("WRITE", "X"),
                                      content="X"))
            w.steps.append(W.Step("marker", ("DEMAND", "crc32", "X"),
                                  content="X", service="crc32", size=64,
                                  cycles=W.sw_cycles("crc32", 64)))
            w.measured = W.baseline_cycles(w)
            return w
        st = W.replay_one(W.Predictor, [chain(True)], 1, prime=1,
                          prime_workloads=[chain(False)], mode="hints",
                          abstraction="concrete",
                          spec_services=("crc32", "sha256"))
        r = W.summarize(st, [chain(True)], 1)
        self.assertEqual(r["speculations"], 1)
        self.assertEqual(r["accepted"], 0)
        self.assertEqual(r["refused_validation"]["generation"], 1)
        self.assertGreaterEqual(r["mispredicts"], 1)
        self.assertEqual(r["guest"], r["baseline"] - r["net_saved"])


class TestObservationMode(unittest.TestCase):
    def test_observation_features_are_physical(self):
        self.assertEqual(set(W.OBSERVATION_FEATURES),
                         {"bus_read", "bus_write", "slot_submit",
                          "slot_readback"})
        for name in W.OBSERVATION_FEATURES:
            self.assertIn(name, W.OBSERVABLE_FEATURES)
        self.assertNotIn("marker", W.OBSERVATION_FEATURES)

    def test_observation_predictor_still_masks_cpu_features(self):
        st = W.Predictor(mode="observation")
        with self.assertRaises(W.FeatureMaskError):
            st.observe(W.ObservableEvent("cpu_pc", ("X",)))

    def test_unknown_mode_rejected(self):
        with self.assertRaises(ValueError):
            W.Predictor(mode="telepathy")


class TestCLIHeldOut(unittest.TestCase):
    def test_held_out_text(self):
        p = run_cli("--held-out")
        self.assertEqual(p.returncode, 0)
        self.assertIn("held-out generalization", p.stdout)
        self.assertIn("validation contract", p.stdout)
        self.assertIn("svc-mix", p.stdout)

    def test_held_out_json_shape(self):
        p = run_cli("--held-out", "--json")
        self.assertEqual(p.returncode, 0)
        d = json.loads(p.stdout)
        self.assertEqual(d["version"], W.VERSION)
        self.assertTrue(d["heldout"])
        self.assertTrue(d["sweep"])
        self.assertTrue(d["validation"])
        self.assertEqual({r["family"] for r in d["heldout"]},
                         set(W.HELDOUT_FAMILIES))
        self.assertEqual({r["adversary"] for r in d["validation"]},
                         {None, "wrong_owner", "wrong_identity", "stale",
                          "all"})
        for row in d["validation"]:
            self.assertIn("refused_validation", row)
            self.assertIn("accepted", row)

    def test_held_out_deterministic_x2(self):
        a = run_cli("--held-out", "--json")
        b = run_cli("--held-out", "--json")
        self.assertEqual(a.returncode, 0)
        self.assertEqual(a.stdout, b.stdout)

    def test_replay_mode_and_topk_flags(self):
        p = run_cli("--replay", "--json", "--mode", "observation",
                    "--topk", "2")
        self.assertEqual(p.returncode, 0)
        d = json.loads(p.stdout)
        self.assertEqual(d["mode"], "observation")
        self.assertEqual(d["topk"], 2)
        self.assertEqual(d["results"][-1]["mode"], "observation")

    def test_unknown_mode_rejected(self):
        p = run_cli("--replay", "--mode", "telepathy")
        self.assertEqual(p.returncode, 2)



class TestA21869ProjectionAndBounds(unittest.TestCase):
    """A2-1869: projection, fixed-point theta, bounded-table determinism and
    the shape of the C-parity matrix."""

    def test_projection_inserts_observable_submits_only(self):
        measured = W.project_slot_submits(W.build_corpus())
        base_all = W.build_corpus()
        for wl, base in zip(measured, base_all):
            subs = [s for s in wl.steps if s.kind == "slot_submit"]
            demands = [s for s in base.steps
                       if s.is_demand and s.service != "read"]
            self.assertEqual(len(subs), len(demands), wl.tool)
            for s in subs:
                self.assertIsNone(s.service)
                self.assertEqual(s.cycles, 0.0)
                self.assertIn(s.symbol[1], ("crc32", "sha256", "copy"))
                self.assertIn(s.kind, W.OBSERVATION_FEATURES)
            self.assertAlmostEqual(W.baseline_cycles(wl), base.measured,
                                   delta=1e-6, msg=wl.tool)

    def test_projection_is_deterministic(self):
        a = [s.to_json() for wl in W.project_slot_submits(W.build_corpus())
             for s in wl.steps]
        b = [s.to_json() for wl in W.project_slot_submits(W.build_corpus())
             for s in wl.steps]
        self.assertEqual(digest(a), digest(b))

    def test_theta_q8_fixed_point(self):
        st = W.Predictor(theta_q8=153)
        self.assertTrue(st._pass_theta(6, 10))     # 153 >= 153
        self.assertFalse(st._pass_theta(5, 10))    # 128 < 153
        st.theta_q8 = 77
        self.assertTrue(st._pass_theta(4, 10))     # 102 >= 77
        self.assertFalse(st._pass_theta(3, 10))    # 76 < 77
        self.assertTrue(st._pass_theta(1, 3))      # 85 >= 77
        self.assertFalse(st._pass_theta(1, 4))     # 64 < 77

    def test_bounded_table_is_deterministic(self):
        train = W.build_heldout("http-get", "train")
        ev = W.build_heldout("http-get", "eval")
        outs = []
        for _ in range(2):
            st = W.replay_one(W.Predictor, [ev], 1, prime=1,
                              prime_workloads=[train], mode="hints",
                              abstraction="role", capacity=16,
                              eviction="lru", theta_q8=153,
                              spec_services=W.Predictor
                              .SPECULATABLE_SERVICES)
            r = W.summarize(st, [ev], 1)
            outs.append(digest({k: r[k] for k in
                                ("speculations", "accepted", "mispredicts",
                                 "guest", "net_saved", "table_entries")}))
        self.assertEqual(outs[0], outs[1])

    def test_parity_matrix_shape(self):
        # A2-1876: 76 replay runs + 5 .a2tr decode summaries.
        specs = W.parity_specs()
        self.assertEqual(len(specs), 76)
        self.assertEqual(len({s["label"] for s in specs}), 76)
        self.assertTrue(any(s.get("primefile") for s in specs))
        self.assertEqual({s["kind"] for s in specs},
                         {"heldout", "measured", "a2tr"})
        self.assertEqual({s["mode"] for s in specs},
                         set(W.PREDICTOR_MODES))
        self.assertEqual({s["eviction"] for s in specs},
                         set(W.EVICTION_POLICIES))
        self.assertEqual({s["admission"] for s in specs},
                         set(W.ADMISSION_POLICIES))
        self.assertIn("burst-mix", {s.get("family") for s in specs})



class TestA21873Phase3(unittest.TestCase):
    """A2-1873: pinned-lru eviction, queue admission control, the bursty
    contention family and the masked .a2tr ingestion bridge."""

    def _heldout(self, fam, cap, eviction, mode="hints"):
        train = W.build_heldout(fam, "train")
        ev = W.build_heldout(fam, "eval")
        st = W.replay_one(W.Predictor, [ev], 1, prime=1,
                          prime_workloads=[train], mode=mode,
                          abstraction="role", capacity=cap,
                          eviction=eviction, theta_q8=153,
                          spec_services=W.Predictor.SPECULATABLE_SERVICES)
        return W.summarize(st, [ev], 1)

    def test_pinned_lru_protects_primed_contexts(self):
        lru = self._heldout("vfs-walk", 64, "lru")
        pin = self._heldout("vfs-walk", 64, "pinned-lru")
        self.assertEqual(lru["accepted"], 0)
        self.assertGreaterEqual(pin["accepted"], 6)
        self.assertGreater(pin["net_saved"], lru["net_saved"])
        lru16 = self._heldout("http-get", 16, "lru")
        pin16 = self._heldout("http-get", 16, "pinned-lru")
        self.assertEqual(lru16["accepted"], 0)
        self.assertGreaterEqual(pin16["accepted"], 3)

    def test_pinned_lru_confidence_promotion(self):
        st = W.Predictor(capacity=8, eviction="pinned-lru")
        ctx = ("RUN", "t")
        for _ in range(5):
            st.scope = None
            st.hist = [ctx]
            st.nhist = 1
            st._table_add(1, (ctx,), ("OPEN", "x"))
        key = (None, 1, (ctx,))
        self.assertIn(key, st.pinned)
        self.assertGreaterEqual(len(st.entries), 1)

    def test_burst_queue_contention_and_admission(self):
        train = W.build_heldout("burst-mix", "train")
        ev = W.build_heldout("burst-mix", "eval")
        for adm in W.ADMISSION_POLICIES:
            st = W.replay_one(W.Predictor, [ev], 1, prime=1,
                              prime_workloads=[train], mode="hints",
                              abstraction="role", capacity=64,
                              eviction="none", theta_q8=153,
                              admission=adm,
                              spec_services=W.Predictor
                              .SPECULATABLE_SERVICES)
            r = W.summarize(st, [ev], 1)
            if adm == "refuse":
                self.assertGreater(r["refused"], 0)
                self.assertEqual(r["replaced"], 0)
                self.assertGreater(r["accepted"], 0)
            else:
                self.assertEqual(r["refused"], 0)
                self.assertGreater(r["replaced"], 0)
                self.assertGreater(r["mispredicts"], 0)

    def test_a2tr_roundtrip_mask_and_polarity(self):
        import tempfile
        mini = [(10, 0xC000, 0x01, W.A2TR_PIN_READ | W.A2TR_FLAG_IOSEL),
                (5, 0xC001, 0x02, W.A2TR_FLAG_DEVSEL)]
        rich = [(1, 0xC000, 0x03, W.A2TR_PIN_READ | W.A2TR_FLAG_IOSEL),
                (2, 0xC001, 0x04, W.A2TR_FLAG_SYNC),
                (3, 0xC002, 0x05, W.A2TR_FLAG_MARKER),
                (4, 0x0300, 0x06, W.A2TR_PIN_READ),
                (5, 0xC003, 0x07, W.A2TR_FLAG_DEVSEL)]
        d = tempfile.mkdtemp()
        try:
            mp = os.path.join(d, "mini.a2tr")
            rp = os.path.join(d, "rich.a2tr")
            W.write_a2tr(mp, mini)
            W.write_a2tr(rp, rich)
            steps, masked, dropped, digest = W.read_a2tr(mp)
            self.assertEqual((len(steps), masked, dropped), (2, 0, 0))
            self.assertEqual(steps[0].kind, "bus_read")   # raw pin HIGH
            self.assertEqual(steps[1].kind, "bus_write")  # raw pin LOW
            self.assertEqual(digest, 0x1f93f521226812c2)
            steps, masked, dropped, _ = W.read_a2tr(rp)
            self.assertEqual((len(steps), masked, dropped), (2, 2, 1))
        finally:
            shutil.rmtree(d, ignore_errors=True)

    def test_a2tr_malformed_fail_closed(self):
        import tempfile
        d = tempfile.mkdtemp()
        try:
            p = os.path.join(d, "x.a2tr")
            W.write_a2tr(p, [(1, 0xC000, 1, W.A2TR_PIN_READ)])
            data = bytearray(open(p, "rb").read())
            for off, val in ((0, 0), (4, 9), (6, 40), (8, 4), (24, 9),
                             (55, 0x91)):
                bad = bytearray(data)
                bad[off] = val
                bp = os.path.join(d, "bad.a2tr")
                with open(bp, "wb") as f:
                    f.write(bytes(bad))
                with self.assertRaises(ValueError):
                    W.read_a2tr(bp)
            with open(p, "wb") as f:
                f.write(bytes(data[:40]))
            with self.assertRaises(ValueError):
                W.read_a2tr(p)
        finally:
            shutil.rmtree(d, ignore_errors=True)

    def test_a2tr_fixtures_are_deterministic(self):
        a = W.a2tr_fixtures()
        b = W.a2tr_fixtures()
        self.assertEqual(digest(a), digest(b))
        self.assertEqual(set(a), {"a2tr-basic", "a2tr-window"})



class TestA21876Phase4(unittest.TestCase):
    """A2-1876: deterministic .a2tr captures with a strict prime/eval split."""

    def test_captures_are_deterministic_and_disjoint(self):
        import tempfile
        d1 = tempfile.mkdtemp()
        d2 = tempfile.mkdtemp()
        try:
            m1 = W.phase4_captures(d1)
            m2 = W.phase4_captures(d2)
            self.assertEqual(digest(m1), digest(m2))
            for rec in m1:
                a = open(os.path.join(d1, rec["file"]), "rb").read()
                b = open(os.path.join(d2, rec["file"]), "rb").read()
                self.assertEqual(a, b, rec["file"])
            # strict split: train and eval captures are distinct files
            names = {r["file"] for r in m1}
            for fam in W.PHASE4_FAMILIES:
                self.assertIn("train-%s.a2tr" % fam, names)
                self.assertIn("eval-%s.a2tr" % fam, names)
                a = open(os.path.join(d1, "train-%s.a2tr" % fam), "rb").read()
                b = open(os.path.join(d1, "eval-%s.a2tr" % fam), "rb").read()
                self.assertNotEqual(a, b, fam)
        finally:
            shutil.rmtree(d1, ignore_errors=True)
            shutil.rmtree(d2, ignore_errors=True)

    def test_capture_chain_anticipates_eval_after_train_prime(self):
        import tempfile
        d = tempfile.mkdtemp()
        try:
            W.phase4_captures(d)
            acc = 0
            for fam in W.PHASE4_FAMILIES:
                train, _, _, _ = W.build_a2tr_workload(
                    os.path.join(d, "train-%s.a2tr" % fam))
                ev, _, _, _ = W.build_a2tr_workload(
                    os.path.join(d, "eval-%s.a2tr" % fam))
                st = W.replay_one(W.Predictor, [ev], 1, prime=1,
                                  prime_workloads=[train],
                                  mode="observation", abstraction="role",
                                  capacity=64, eviction="pinned-lru",
                                  theta_q8=153,
                                  spec_services=W.Predictor
                                  .SPECULATABLE_SERVICES)
                r = W.summarize(st, [ev], 1)
                self.assertGreater(r["speculations"], 0, fam)
                self.assertEqual(r["refused_validation"]["identity"] +
                                 r["refused_validation"]["owner"] +
                                 r["refused_validation"]["generation"], 0,
                                 fam)
                acc += r["accepted"]
            self.assertGreater(acc, 0)
        finally:
            shutil.rmtree(d, ignore_errors=True)
        # the RTL-sim tap reference records raw pin polarity 1 = READ


if __name__ == "__main__":
    unittest.main(verbosity=2)
