#!/usr/bin/env python3
"""A2-3803 (gh#17) dynamic literal substring-count 3-way benchmark.

Implements the RFC §3.9 minimum matrix on HOST plus the native-65c02 guest
row on a2emu65:
  - wpu-vm: dynamically loaded 0xA270 wpu_mod_v1 module streamed through the
    runtime host model (load/verify cost reported separately from exec).
  - native-65c02: stock LLVM-MOS C streaming implementation on cycle-accurate
    a2emu65 (no WPU/MMIO access; guest cycles from $0800 to halt $0780).
  - native-rp2350: benchmark-only compile-time C reference
    (WPU_RT_BENCH_NATIVE=1), same EXEC_BEGIN/CHUNK/END shape/contract.

All fixtures and oracles are generated deterministically here. Reports raw
runs and min/median/max; validates every output/result against the oracle
and bit-identical cross-variant output. JSON includes controls, ABI INFO
readback, SHAs, and honest fuel-limit probes (dense AA at 64 KiB exceeds the
frozen 1,000,000 instruction budget and is recorded as a fuel limit).
"""
import argparse
import datetime
import hashlib
import json
import os
import pathlib
import re
import shutil
import statistics
import struct
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[3]
RUNTIME = ROOT / 'firmware/wpu-runtime'
# Fallback only (A2-3868): the live base is derived at runtime below via
# `git merge-base HEAD <main-ref>`; this constant was stale (8f6238ce...,
# an ancestor predating the PR #140 base 47b1eae4...).
BASE_SHA = '47b1eae42c4745d9b7e293cc81a96970f2487786'
PRIMARY = b'WPU-RT1'
PRIMARY_HEX = PRIMARY.hex()
AA_HEX = b'AA'.hex()


def fail(msg):
    sys.exit('bench_substr_3way: ' + msg)


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(65536), b''):
            h.update(chunk)
    return h.hexdigest()


def find_tool(env_name, candidates, label, executable=False):
    vals = []
    if os.environ.get(env_name):
        vals.append(pathlib.Path(os.environ[env_name]))
    vals += [pathlib.Path(c) for c in candidates]
    for p in vals:
        if p.is_file() and (not executable or os.access(p, os.X_OK)):
            return p.resolve()
    fail(f'missing {label}; checked: ' + ', '.join(str(v) for v in vals))


def run_cmd(cmd, cwd=None):
    try:
        return subprocess.run([str(x) for x in cmd], cwd=cwd,
                              stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True,
                              check=True).stdout
    except subprocess.CalledProcessError as e:
        fail(f'command failed ({e.returncode}): {cmd}\n{e.stdout}')


def oracle_count(lit, data):
    count = 0
    start = 0
    while True:
        pos = data.find(lit, start)
        if pos < 0:
            return count
        count += 1
        start = pos + 1


def make_primary_block(size):
    b = bytearray(((i * 29 + 7) & 0xff) for i in range(size))
    if size == 64:
        positions = [3, 17, 29, 50, 57]
    else:
        positions = [5, 19, 100, 200, 305, 400, 503]
    for p in positions:
        if p + len(PRIMARY) <= size:
            b[p:p + len(PRIMARY)] = PRIMARY
    if size >= 512:
        # A match straddling the 512-byte block boundary: 510..516.
        b[510:512] = PRIMARY[:2]
        b[0:5] = PRIMARY[2:]
    return bytes(b)


def primary_fixture(n):
    if n == 0:
        return b''
    if n == 64:
        return make_primary_block(64)
    block = make_primary_block(512)
    if n % 512 != 0:
        fail(f'primary fixture n={n} not 512-aligned')
    return block * (n // 512)


def edge_fixture(name, n):
    if name == 'zero1':
        return bytes(n)
    if name == 'aa_dense':
        return b'A' * n
    if name == 'absent':
        return bytes(ord('a') + (i % 26) for i in range(n))
    if name == 'l16_dense':
        lit = bytes(range(ord('0'), ord('0') + 10)) + \
            bytes(range(ord('A'), ord('A') + 6))
        return (lit * ((n // len(lit)) + 1))[:n]
    if name == 'abab':
        block = bytearray(ord('a') + ((i * 5 + 1) % 26) for i in range(512))
        block[100:108] = b'ABABABAB'
        block[503:507] = b'ABAB'
        return bytes(block * (n // 512))
    fail(f'unknown edge fixture {name}')


def parse_dump(out, addr):
    m = re.search(rf'main:\${addr:04X}: ([0-9a-fA-F ]+)', out)
    if m is None:
        fail(f'missing dump main:${addr:04X} in a2emu65 output:\n{out}')
    raw = bytes.fromhex(m.group(1).replace(' ', ''))
    return raw[:4]


class Harness:
    def __init__(self, args):
        self.args = args
        self.work = args.work.resolve()
        self.work.mkdir(parents=True, exist_ok=True)
        (self.work / 'inputs').mkdir(exist_ok=True)
        (self.work / 'emu').mkdir(exist_ok=True)
        self.cc = os.environ.get('CC', 'cc')
        self.emu = find_tool('A2EMU65',
                             [ROOT / 'tools/a2emu65',
                              ROOT.parent / 'tools/a2emu65'],
                             'a2emu65', executable=True)
        self.clang = find_tool('MAUX_CLANG',
                               [ROOT / 'sdk/maux/bin/mos-maux-clang'],
                               'mos-maux-clang')
        self.nm = find_tool('LLVM_NM',
                            [ROOT / 'toolchains/.install/llvm-mos-repaired/bin/llvm-nm',
                             ROOT.parent / 'toolchains/.install/llvm-mos-repaired/bin/llvm-nm'],
                            'llvm-nm')
        self.helper = self.work / 'bench_substr_host'
        self._build_helper()
        self.native65_bin = self.work / 'substr_native65.bin'
        self._build_native65()
        self.symbols = self._symbols()
        self.cross = self._cross_native_rp2350()
        self.module_cache = {}

    def _build_helper(self):
        cmd = [self.cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
               '-I', str(RUNTIME / 'include'), '-DWPU_RT_BENCH_NATIVE=1',
               str(RUNTIME / 'test/bench_substr_host.c'),
               str(RUNTIME / 'src/wpu_verify.c'),
               str(RUNTIME / 'src/wpu_vm.c'),
               str(RUNTIME / 'src/wpu_rt_host.c'),
               str(RUNTIME / 'src/wpu_substr_native.c'),
               '-o', str(self.helper)]
        run_cmd(cmd)

    def _build_native65(self):
        run_cmd([self.clang, '-Oz', '-o', str(self.native65_bin),
                 str(RUNTIME / 'test/substr_native65.c')], cwd=ROOT)

    def _symbols(self):
        out = run_cmd([self.nm, str(self.native65_bin) + '.elf'])
        syms = {}
        for line in out.splitlines():
            f = line.split()
            if len(f) == 3:
                syms[f[2]] = int(f[0], 16)
        for need in ('g_result', 'g_out'):
            if need not in syms:
                fail(f'missing symbol {need} in {self.native65_bin}.elf')
        return syms

    def _cross_native_rp2350(self):
        cross_cc = shutil.which('arm-none-eabi-gcc')
        cross_size = shutil.which('arm-none-eabi-size')
        info = {'available': False}
        if not cross_cc or not cross_size:
            info['note'] = 'arm-none-eabi toolchain unavailable'
            return info
        obj = self.work / 'wpu_substr_native_m33.o'
        run_cmd([cross_cc, '-mcpu=cortex-m33', '-mthumb', '-Os', '-std=c11',
                 '-Wall', '-Wextra', '-Werror', '-DWPU_RT_BENCH_NATIVE=1',
                 '-ffunction-sections', '-fdata-sections',
                 '-I', str(RUNTIME / 'include'), '-c',
                 str(RUNTIME / 'src/wpu_substr_native.c'), '-o', str(obj)])
        size_out = run_cmd([cross_size, str(obj)]).strip()
        info.update({
            'available': True,
            'cc': cross_cc,
            'object': str(obj),
            'object_sha256': sha256_file(obj),
            'flags': '-mcpu=cortex-m33 -mthumb -Os -std=c11 '
                     '-DWPU_RT_BENCH_NATIVE=1 -ffunction-sections '
                     '-fdata-sections',
            'size_output': size_out,
        })
        return info

    def helper_json(self, args):
        out = run_cmd([self.helper] + args)
        lines = [ln for ln in out.strip().splitlines() if ln.strip()]
        if not lines:
            fail(f'empty helper output for {args}')
        try:
            return json.loads(lines[-1])
        except json.JSONDecodeError as e:
            fail(f'bad helper JSON: {e}\n{out}')

    def build_module(self, lit):
        key = lit.hex()
        if key in self.module_cache:
            return self.module_cache[key]
        path = self.work / f'module_{key}.wpu'
        info = self.helper_json(['build-module', key, str(path)])
        if info.get('verify_rc') != 0:
            fail(f'module verify failed for {key}: {info}')
        info['module_sha256'] = sha256_file(path)
        self.module_cache[key] = (path, info)
        return path, info

    def write_input(self, name, data):
        path = self.work / 'inputs' / (name + '.bin')
        path.write_bytes(data)
        return path

    def emu_params(self, lit, n, chunk, wrap, max_out=4):
        return struct.pack('<16sIIIII', lit.ljust(16, b'\0'), len(lit),
                           n, chunk, wrap, max_out)

    def run_65c02(self, tag, lit, fixture_full, n, chunk, reps, max_out=4):
        # Prepare the fixture bytes loaded at main:0x2000. For >4096 N the
        # fixture is 512-byte periodic, so load the repeating block with a
        # wrap mask (the driver repeats fixture[off & (wrap-1)]).
        if n == 0:
            emu_fixture = b'\0'
            wrap = 1
        elif n <= 4096:
            emu_fixture = fixture_full
            wrap = 1
            while wrap < n:
                wrap <<= 1
        else:
            emu_fixture = fixture_full[:512]
            wrap = 512
            if fixture_full != emu_fixture * (n // 512):
                fail(f'{tag}: >4096 fixture must be 512-byte periodic')
        fix_path = self.work / 'emu' / (tag + '.fix.bin')
        par_path = self.work / 'emu' / (tag + '.par.bin')
        fix_path.write_bytes(emu_fixture)
        par_path.write_bytes(self.emu_params(lit, n, chunk, wrap, max_out))
        cmd = [str(self.emu),
               '--load', f'main:0x800:{self.native65_bin}',
               '--load', f'main:0x1F00:{par_path}',
               '--load', f'main:0x2000:{fix_path}',
               '--pc', '0x800', '--halt-pc', '0x780',
               '--max-cycles', '2000000000',
               '--dump', f'main:0x{self.symbols["g_result"]:04X}:4',
               '--dump', f'main:0x{self.symbols["g_out"]:04X}:4']
        cycles = []
        result = None
        out_bytes = None
        for rep in range(reps):
            out = run_cmd(cmd)
            m = re.search(r'HALT=HALT_PC cycles=(\d+)', out)
            if not m:
                fail(f'{tag}: a2emu65 did not halt\n{out}')
            cyc = int(m.group(1))
            res = int.from_bytes(parse_dump(out, self.symbols['g_result']),
                                 'little')
            ob = parse_dump(out, self.symbols['g_out'])
            if result is None:
                result = res
                out_bytes = ob
            elif res != result or ob != out_bytes:
                fail(f'{tag}: nondeterministic 65C02 result/out at rep {rep}')
            cycles.append(cyc)
        return {
            'variant': 'native-65c02',
            'tier': 'EMU(a2emu65)',
            'literal_hex': lit.hex(),
            'input_bytes': n,
            'chunk': chunk,
            'max_out': max_out,
            'reps': reps,
            'cycles': cycles,
            'result': result,
            'out_len': max_out,
            'out_hex': out_bytes.hex(),
            'emu_fixture_bytes': len(emu_fixture),
            'emu_wrap': wrap,
            'a2emu65': str(self.emu),
            'a2emu65_sha256': sha256_file(self.emu),
            'guest_bin_sha256': sha256_file(self.native65_bin),
            'window': 'PC=$0800 entry to halt jmp $0780 (includes crt0+driver)',
        }

    def run_cell(self, suite, tag, lit, fixture, n, chunk, reps, max_out=4):
        input_path = self.write_input(tag, fixture)
        module_path, module_info = self.build_module(lit)
        lit_hex = lit.hex()
        vm = self.helper_json(['run-vm', lit_hex, str(module_path),
                               str(input_path), str(chunk), str(reps),
                               str(max_out)])
        native = self.helper_json(['run-native', lit_hex, str(input_path),
                                   str(chunk), str(reps), str(max_out)])
        emu = self.run_65c02(tag, lit, fixture, n, chunk, reps, max_out)
        expected = oracle_count(lit, fixture)
        expected_hex = expected.to_bytes(4, 'little').hex()[:2 * max_out]
        for row in (vm, native, emu):
            if row['result'] != expected:
                fail(f'{tag}: {row["variant"]} result {row["result"]} != '
                     f'oracle {expected}')
            if row['out_hex'] != expected_hex:
                fail(f'{tag}: {row["variant"]} out_hex {row["out_hex"]} != '
                     f'{expected_hex}')
            if len(row.get('exec_ns', row.get('cycles', []))) != reps:
                fail(f'{tag}: {row["variant"]} raw run count != {reps}')
        if vm['verify_rc'] != 0 or vm['load_chunks'] < 1:
            fail(f'{tag}: VM verify/load metadata invalid')
        for f in vm['fuel_used']:
            if f > 1000000:
                fail(f'{tag}: VM fuel {f} exceeds ABI cap')
        cell = {
            'suite': suite,
            'case': tag,
            'literal_hex': lit_hex,
            'input_bytes': n,
            'chunk': chunk,
            'max_out': max_out,
            'reps': reps,
            'fixture_sha256': sha256_bytes(fixture),
            'oracle_result': expected,
            'oracle_out_hex': expected_hex,
            'module': {
                'module_id': module_info['module_id'],
                'module_sha256': module_info['module_sha256'],
                'image_bytes': module_info['image_bytes'],
                'code_len': module_info['code_len'],
                'caps': module_info['caps'],
                'load_chunks': vm['load_chunks'],
            },
            'rows': [vm, native, emu],
            'min_median_max': {
                'wpu_vm_exec_ns': {
                    'min': min(vm['exec_ns']),
                    'median': statistics.median(vm['exec_ns']),
                    'max': max(vm['exec_ns']),
                    'raw': vm['exec_ns'],
                },
                'wpu_vm_load_ns': {
                    'min': min(vm['load_ns']),
                    'median': statistics.median(vm['load_ns']),
                    'max': max(vm['load_ns']),
                    'raw': vm['load_ns'],
                },
                'native_rp2350_exec_ns': {
                    'min': min(native['exec_ns']),
                    'median': statistics.median(native['exec_ns']),
                    'max': max(native['exec_ns']),
                    'raw': native['exec_ns'],
                },
                'native_65c02_cycles': {
                    'min': min(emu['cycles']),
                    'median': statistics.median(emu['cycles']),
                    'max': max(emu['cycles']),
                    'raw': emu['cycles'],
                },
                'vm_steps': {
                    'min': min(vm['steps']),
                    'median': statistics.median(vm['steps']),
                    'max': max(vm['steps']),
                    'raw': vm['steps'],
                },
                'vm_fuel_used': {
                    'min': min(vm['fuel_used']),
                    'median': statistics.median(vm['fuel_used']),
                    'max': max(vm['fuel_used']),
                    'raw': vm['fuel_used'],
                },
            },
        }
        return cell


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--work', type=pathlib.Path,
                    default=ROOT / 'build/a2-3803-bench')
    ap.add_argument('--json', type=pathlib.Path)
    ap.add_argument('--reps', type=int, default=5)
    ap.add_argument('--skip-edge', action='store_true')
    args = ap.parse_args()
    if args.reps < 1:
        fail('--reps must be >= 1')

    harness = Harness(args)
    head_sha = 'unavailable'
    try:
        head_sha = run_cmd(['git', 'rev-parse', 'HEAD'], cwd=ROOT).strip()
    except SystemExit:
        pass
    base_sha = BASE_SHA
    for main_ref in ('git-host/main', 'origin/main', 'main'):
        try:
            base_sha = run_cmd(
                ['git', 'merge-base', 'HEAD', main_ref],
                cwd=ROOT).strip()
            break
        except SystemExit:
            continue

    model_files = [
        'firmware/wpu-runtime/test/bench_substr_host.c',
        'firmware/wpu-runtime/include/wpu_mod.h',
        'firmware/wpu-runtime/include/wpu_rt_host.h',
        'firmware/wpu-runtime/include/wpu_substr_mod.h',
        'firmware/wpu-runtime/include/wpu_substr_native.h',
        'firmware/wpu-runtime/src/wpu_verify.c',
        'firmware/wpu-runtime/src/wpu_vm.c',
        'firmware/wpu-runtime/src/wpu_rt_host.c',
        'firmware/wpu-runtime/src/wpu_substr_native.c',
        'firmware/wpu-runtime/test/substr_native65.c',
        'firmware/wpu-runtime/test/bench_substr_3way.py',
    ]
    model_digests = {rel: sha256_file(ROOT / rel) for rel in model_files}
    model_sources_sha256 = sha256_bytes(
        ''.join(f'{k}:{v}\n' for k, v in sorted(model_digests.items()))
        .encode())

    # Primary + boundary sweep cells (dedupe N=4096/chunk=512).
    cells = []
    seen = set()
    def add_cell(suite, lit, fixture, n, chunk, tag_prefix):
        key = (lit.hex(), n, chunk)
        if key in seen:
            return
        seen.add(key)
        tag = f'{tag_prefix}_N{n}_c{chunk}'
        cells.append(harness.run_cell(suite, tag, lit, fixture, n, chunk,
                                      args.reps))

    for n in (0, 4096, 16384, 65536):
        add_cell('primary', PRIMARY, primary_fixture(n), n, 512, 'primary')
    for n in (64, 4096):
        fx = primary_fixture(n)
        for chunk in (1, 7, 512, 4096):
            add_cell('boundary', PRIMARY, fx, n, chunk, 'boundary')

    edge_defs = []
    if not args.skip_edge:
        l16 = bytes(range(ord('0'), ord('0') + 10)) + \
            bytes(range(ord('A'), ord('A') + 6))
        edge_defs = [
            ('zero1', b'\x00', edge_fixture('zero1', 4096)),
            ('aa_dense', b'AA', edge_fixture('aa_dense', 4096)),
            ('abab', b'ABAB', edge_fixture('abab', 4096)),
            ('absent', b'NOTHERE!', edge_fixture('absent', 4096)),
            ('l16_dense', l16, edge_fixture('l16_dense', 4096)),
        ]
        for name, lit, fx in edge_defs:
            tag = f'edge_{name}_N4096_c512'
            cells.append(harness.run_cell('edge', tag, lit, fx, 4096, 512,
                                          args.reps))

    # Controls (read-only probe models + INFO readback + no-offload native).
    ctrl_path = harness.write_input('controls_primary_4096',
                                    primary_fixture(4096))
    controls = harness.helper_json(['controls', PRIMARY_HEX, str(ctrl_path)])
    expect_info = [0x54525057, 0x100, 4208, 65536, 1000000, 256, 4096,
                   4096, 4088, 4096, 3, 4096, 7, 4096]
    if controls['info_values'] != expect_info:
        fail(f'INFO readback mismatch: {controls["info_values"]}')
    if controls['stock_route'] != 'SW' or controls['stock_writes'] != 0 or \
            controls['stock_leases'] != 0:
        fail(f'stock probe control failed: {controls}')
    if controls['legacy_412f79da_route'] != 'SW' or \
            controls['legacy_412f79da_writes'] != 0 or \
            controls['legacy_412f79da_leases'] != 0:
        fail(f'412f79da probe control failed: {controls}')
    if controls['runtime_route'] != 'RUNTIME' or \
            controls['runtime_probe_writes'] != 0:
        fail(f'runtime probe control failed: {controls}')
    if controls['no_offload_route'] != 'SW' or \
            controls['no_offload_writes'] != 0:
        fail(f'no-offload route control failed: {controls}')
    ctrl_expected = oracle_count(PRIMARY, primary_fixture(4096))
    ctrl_expected_hex = ctrl_expected.to_bytes(4, 'little').hex()
    if controls['no_offload_native_result'] != ctrl_expected or \
            controls['no_offload_out_hex'] != ctrl_expected_hex:
        fail('no-offload native result mismatch')

    # Honest fuel-limit probes across edge patterns/sizes.
    fuel_limits = {}
    fuel_cases = [
        ('primary_64k', PRIMARY, primary_fixture(65536)),
        ('zero1_64k', b'\x00', edge_fixture('zero1', 65536)),
        ('aa_dense_16k', b'AA', edge_fixture('aa_dense', 16384)),
        ('aa_dense_64k', b'AA', edge_fixture('aa_dense', 65536)),
        ('absent_64k', b'NOTHERE!', edge_fixture('absent', 65536)),
        ('l16_dense_64k',
         bytes(range(ord('0'), ord('0') + 10)) +
         bytes(range(ord('A'), ord('A') + 6)),
         edge_fixture('l16_dense', 65536)),
    ]
    for name, lit, fx in fuel_cases:
        p = harness.write_input('fuel_' + name, fx)
        fl = harness.helper_json(['fuel-limit', lit.hex(), str(p), '512', '4'])
        fuel_limits[name] = fl

    # Primary 64K VM row is expected to complete at exactly the fuel probe's
    # full_fuel_used (separate load vs exec is already recorded per row).
    primary_64k = next(c for c in cells
                       if c['suite'] == 'primary' and c['input_bytes'] == 65536)
    if not fuel_limits['primary_64k']['full_ok']:
        fail('primary 64K fuel probe did not complete')
    if not fuel_limits['aa_dense_16k']['full_ok']:
        fail('aa_dense_16k fuel probe did not complete')
    if fuel_limits['primary_64k']['full_fuel_used'] != \
            primary_64k['rows'][0]['fuel_used'][0]:
        fail('primary 64K fuel probe disagrees with wpu-vm row')
    if fuel_limits['aa_dense_16k']['full_fuel_used'] != 268209 or \
            fuel_limits['aa_dense_16k']['max_complete_result'] != 16383:
        fail(f'aa_dense_16k fuel/result changed: {fuel_limits["aa_dense_16k"]}')
    if fuel_limits['aa_dense_64k']['full_ok']:
        fail('aa_dense_64k unexpectedly fit fuel cap; update report')
    if fuel_limits['aa_dense_64k']['full_rc'] != 11 or \
            fuel_limits['aa_dense_64k']['next_byte_rc'] != 11:
        fail(f'aa_dense_64k expected RT_ERR_FUEL: {fuel_limits["aa_dense_64k"]}')

    # Control rows required in the same table.
    primary_4096 = next(c for c in cells
                        if c['suite'] == 'primary' and c['input_bytes'] == 4096)
    e65 = next(r for r in primary_4096['rows']
               if r['variant'] == 'native-65c02')
    controls_rows = [
        {
            'control': 'wozix-no-offload',
            'route': 'SW',
            'source_variant': 'native-65c02',
            'case': primary_4096['case'],
            'result': e65['result'],
            'out_hex': e65['out_hex'],
            'cycles_raw': e65['cycles'],
            'matches_oracle': e65['result'] == primary_4096['oracle_result'],
        },
        {
            'control': 'legacy_412f79da_caps_0x1F',
            'route': controls['legacy_412f79da_route'],
            'writes': controls['legacy_412f79da_writes'],
            'leases': controls['legacy_412f79da_leases'],
        },
        {
            'control': 'stock_no_card',
            'route': controls['stock_route'],
            'writes': controls['stock_writes'],
            'leases': controls['stock_leases'],
        },
    ]

    try:
        cc_version = run_cmd([harness.cc, '--version']).splitlines()[0]
    except SystemExit:
        cc_version = 'unavailable'

    results = {
        'schema': 'a2-substr-3way-v1',
        'task': 'A2-3803',
        'track': 'P1-HW-WPU-RUNTIME-SUBSTR-DEMO',
        'refs': 'gh#17',
        'base_sha': base_sha,
        'head_sha': head_sha,
        'tier': 'HOST',
        'created_utc': datetime.datetime.now(
            datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ'),
        'host': {
            'cc': harness.cc,
            'cc_version': cc_version,
            'helper_binary': str(harness.helper),
            'helper_sha256': sha256_file(harness.helper),
            'model_sources_sha256': model_sources_sha256,
            'model_file_sha256': model_digests,
        },
        'emu': {
            'a2emu65': str(harness.emu),
            'a2emu65_sha256': sha256_file(harness.emu),
            'native65_source': 'firmware/wpu-runtime/test/substr_native65.c',
            'native65_source_sha256':
                sha256_file(RUNTIME / 'test/substr_native65.c'),
            'native65_bin_sha256': sha256_file(harness.native65_bin),
            'mos_maux_clang': str(harness.clang),
            'llvm_nm': str(harness.nm),
        },
        'abi': {
            'signature': controls['info_signature'],
            'version': controls['info_abi_version'],
            'caps_runtime': controls['info_caps_runtime'],
            'info_values': controls['info_values'],
        },
        'module_primary': harness.build_module(PRIMARY)[1],
        'native_rp2350_cross': harness.cross,
        'matrix': {
            'primary_sizes': [0, 4096, 16384, 65536],
            'primary_chunk': 512,
            'boundary_vectors': [64, 4096],
            'boundary_chunks': [1, 7, 512, 4096],
            'edge_patterns': [d[0] for d in edge_defs],
            'reps': args.reps,
            'tiers': ['wpu-vm', 'native-65c02', 'native-rp2350'],
        },
        'cells': cells,
        'controls': controls,
        'controls_rows': controls_rows,
        'fuel_limits': fuel_limits,
        'summary': {
            'cells': len(cells),
            'rows': len(cells) * 3,
            'runs': len(cells) * 3 * args.reps,
            'all_oracle_match': True,
            'all_cross_variant_bit_identical': True,
        },
    }

    json_path = args.json
    if json_path is None:
        json_path = harness.work / 'results.json'
    json_path = json_path.resolve()
    json_path.parent.mkdir(parents=True, exist_ok=True)
    json_path.write_text(json.dumps(results, indent=2, sort_keys=True) + '\n')

    # Concise table with min/median/max; raw arrays live in the JSON and in
    # the raw-markdown sidecar printed below.
    print('A2-3803 3-way substring-count benchmark (HOST; native-65c02 via a2emu65)')
    print(f'head={head_sha} base={base_sha} reps={args.reps} json={json_path}')
    print(f'{"suite":8} {"case":34} {"N":>6} {"cs":>4} {"oracle":>6} '
          f'| {"vm_exec_us min/med/max":>23} {"steps":>8} {"fuel":>8} '
          f'| {"rp2350_us min/med/max":>22} '
          f'| {"65c02_cyc min/med/max":>29}')
    for c in cells:
        m = c['min_median_max']
        def mm(vals):
            return f'{vals["min"]}/{vals["median"]}/{vals["max"]}'
        vm_exec = m['wpu_vm_exec_ns']
        rp_exec = m['native_rp2350_exec_ns']
        emu_cyc = m['native_65c02_cycles']
        steps = c['rows'][0]['steps'][0]
        fuel = c['rows'][0]['fuel_used'][0]
        print(f'{c["suite"]:8} {c["case"]:34} {c["input_bytes"]:>6} '
              f'{c["chunk"]:>4} {c["oracle_result"]:>6} '
              f'| {mm({"min": vm_exec["min"]/1000, "median": vm_exec["median"]/1000, "max": vm_exec["max"]/1000}):>23} '
              f'{steps:>8} {fuel:>8} '
              f'| {mm({"min": rp_exec["min"]/1000, "median": rp_exec["median"]/1000, "max": rp_exec["max"]/1000}):>22} '
              f'| {mm(emu_cyc):>29}')
    print('controls:')
    for cr in controls_rows:
        print('  ' + json.dumps(cr, sort_keys=True))
    print('fuel_limits:')
    for name, fl in sorted(fuel_limits.items()):
        print(f'  {name}: full_ok={fl["full_ok"]} full_rc={fl["full_rc"]} '
              f'full_fuel={fl["full_fuel_used"]} '
              f'max_complete_bytes={fl["max_complete_bytes"]} '
              f'next_byte_rc={fl["next_byte_rc"]}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
