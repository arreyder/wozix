#!/usr/bin/env python3
"""A2-4098 (gh#93 / gh#17) 4-mesh CPU-vs-WPU escalating geometry benchmark.

Rows per mesh (cube 8v -> icosa 12v -> torus32 32v -> mesh64 64v):
  - native-65c02 (EMU): wpu_geom_ref.h compiled with LLVM-MOS -Oz (mos-maux-clang),
    executed on cycle-accurate a2emu65. Per-frame cycles are the exact
    difference between F=2 and F=1 frame runs (crt0/driver excluded).
  - bus (EMU): the same driver's Slot-1 FIFO ($C096) loop writing the
    12-byte request and reading N*4 response bytes, measured on a2emu65
    as (in/out run) - (0/0 run) for one frame.
  - wpu-vm (HOST): real wpu_rt_host runtime + 0xA2C3 module: exact fuel
    (VM instructions) per frame and host wall time.
  - native-m33: wpu_geom_native.c arm-none-eabi-gcc -Os -mcpu=cortex-m33
    code size (no M33 timing: no hardware in this task).
End-to-end WPU cost in 1 MHz 65C02 cycles = measured bus cycles + MODEL
WPU compute time (fuel * CPI / f_wpu, both explicit assumptions, printed).
65C02 output bytes are checked bit-identical against the host VM output.
"""
import json
import pathlib
import re
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[3]
RT = ROOT / 'firmware/wpu-runtime'
WORK = RT / 'build/bench-geom'
MESHES = ['cube', 'icosa', 'torus32', 'mesh64']
# MODEL assumptions for the WPU-side VM compute term (Trusted, not measured):
WPU_HZ = 150_000_000          # RP2350 default clock
VM_CPI = 25                   # assumed M33 cycles per interpreted VM step
A2_HZ = 1_020_484             # Apple II NTSC CPU clock


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode != 0:
        sys.exit(f'bench_geom_3way: {cmd[0]} failed rc={r.returncode}\n'
                 f'{r.stdout}\n{r.stderr}')
    return r.stdout


def tool(name, cands):
    for c in cands:
        if c and pathlib.Path(c).exists():
            return str(c)
    w = shutil.which(name)
    if not w:
        sys.exit(f'bench_geom_3way: missing {name}')
    return w


def main():
    WORK.mkdir(parents=True, exist_ok=True)
    tc = ROOT / 'toolchains/.install/llvm-mos/bin'
    # Same pinned LLVM-MOS as the A2-3803 harness; mos-maux-clang links at
    # $0800 (raw .bin) which a2emu65 loads directly. mos-apple2-clang emits
    # a DOS 3.3 header/$0803 layout that this raw loader does not handle.
    clang = tool('mos-maux-clang', [ROOT / 'sdk/maux/bin/mos-maux-clang'])
    nm = tool('llvm-nm', [tc / 'llvm-nm'])
    emu = tool('a2emu65', [ROOT / 'tools/a2emu65'])
    helper = WORK / 'bench_geom_host'
    run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
         '-I', str(RT / 'include'), str(RT / 'test/bench_geom_host.c'),
         str(RT / 'src/wpu_verify.c'), str(RT / 'src/wpu_vm.c'),
         str(RT / 'src/wpu_rt_host.c'), str(RT / 'src/wpu_geom_native.c'),
         '-o', str(helper)])
    guest = WORK / 'bench_geom_65c02.bin'
    run([clang, '-Oz', '-I', str(RT / 'include'), '-o', str(guest),
         str(RT / 'test/bench_geom_65c02.c')])
    syms = {}
    for ln in run([nm, str(guest) + '.elf']).splitlines():
        f = ln.split()
        if len(f) == 3:
            syms[f[2]] = int(f[0], 16)
    g_out = syms['g_out']

    m33 = {'available': False}
    acc, asz = shutil.which('arm-none-eabi-gcc'), shutil.which('arm-none-eabi-size')
    if acc and asz:
        obj = WORK / 'wpu_geom_native_m33.o'
        run([acc, '-mcpu=cortex-m33', '-mthumb', '-Os', '-std=c11', '-Wall',
             '-Wextra', '-Werror', '-ffunction-sections', '-fdata-sections',
             '-I', str(RT / 'include'), '-c', str(RT / 'src/wpu_geom_native.c'),
             '-o', str(obj)])
        out = run([asz, str(obj)]).splitlines()[1].split()
        m33 = {'available': True, 'text': int(out[0]), 'data': int(out[1]),
               'bss': int(out[2])}
        vobj = WORK / 'wpu_vm_m33.o'
        run([acc, '-mcpu=cortex-m33', '-mthumb', '-Os', '-std=c11', '-Wall',
             '-Wextra', '-Werror', '-I', str(RT / 'include'), '-c',
             str(RT / 'src/wpu_vm.c'), '-o', str(vobj)])
        m33['vm_text'] = int(run([asz, str(vobj)]).splitlines()[1].split()[0])

    def emu_run(par, dump_len=0):
        p = WORK / 'par.bin'
        p.write_bytes(bytes(par))
        cmd = [emu, '--load', f'main:0x800:{guest}', '--load', f'main:0x4000:{p}',
               '--pc', '0x800', '--halt-pc', '0x780', '--max-cycles', '200000000']
        if dump_len:
            cmd += ['--dump', f'main:0x{g_out:04X}:{dump_len}']
        out = run(cmd)
        m = re.search(r'HALT=HALT_PC cycles=(\d+)', out)
        if not m:
            sys.exit(f'bench_geom_3way: a2emu65 no halt\n{out}')
        dump = None
        if dump_len:
            d = re.search(rf'main:\${g_out:04X}: ([0-9a-fA-F ]+)', out)
            dump = bytes.fromhex(d.group(1).replace(' ', ''))[:dump_len]
        return int(m.group(1)), dump

    results = {}
    for vp, vpname in ((0, '80x24'), (2, '280x192')):
        host = [json.loads(l) for l in run([str(helper), '1', str(vp)]).split('\n') if l]
        hostw = [json.loads(l) for l in run([str(helper), '4096', str(vp)]).split('\n') if l]
        rows = []
        for mi, name in enumerate(MESHES):
            h, hw = host[mi], hostw[mi]
            nout = h['out_bytes']
            c1, d1 = emu_run([0, mi, 1, vp, 0, 0, 0], nout)
            c2, _ = emu_run([0, mi, 2, vp, 0, 0, 0])
            if d1.hex() != h['out_hex_last']:
                sys.exit(f'bench_geom_3way: 65C02 vs WPU-VM output mismatch {name} {vpname}\n65c02 {d1.hex()}\nwpuvm {h["out_hex_last"]}')
            b0, _ = emu_run([1, mi, 1, vp, 0, 0, 0])
            b1, _ = emu_run([1, mi, 1, vp, 12, nout & 255, nout >> 8])
            cpu = c2 - c1
            bus = b1 - b0
            wpu_us = hw['fuel_mean'] * VM_CPI / WPU_HZ * 1e6
            wpu_a2 = wpu_us * A2_HZ / 1e6
            e2e = bus + wpu_a2
            rows.append({
                'mesh': name, 'nv': h['nv'], 'ne': h['ne'],
                'cpu65_cycles_frame': cpu, 'bus_in': 12, 'bus_out': nout,
                'bus65_cycles_frame': bus, 'fuel_frame_mean': hw['fuel_mean'],
                'fuel_frame_max': hw['fuel_max'], 'module_bytes': h['module_bytes'],
                'vm_host_ns_frame': hw['vm_ns_per_frame'],
                'native_host_ns_frame': hw['native_host_ns_per_frame'],
                'wpu_vm_model_a2_cycles': round(wpu_a2, 1),
                'e2e_wpu_vm_a2_cycles': round(e2e, 1),
                'speedup_vm': round(cpu / e2e, 2),
                'speedup_native_bus_bound': round(cpu / bus, 2),
                'bit_exact_65c02_vs_vm': True,
            })
        results[vpname] = rows
    doc = {'assumptions': {'wpu_hz': WPU_HZ, 'vm_cpi': VM_CPI, 'a2_hz': A2_HZ},
           'm33': m33, 'tools': {'clang': clang, 'a2emu65': emu}, 'results': results}
    (WORK / 'bench_geom.json').write_text(json.dumps(doc, indent=1))
    print(f"m33 native geom: {m33}")
    for vpname, rows in results.items():
        print(f'\n## viewport {vpname}  (MODEL: VM CPI={VM_CPI} @ {WPU_HZ/1e6:.0f} MHz)')
        print('| mesh | v/e | 65C02 cyc/frame (EMU) | bus in+out B | bus cyc (EMU) '
              '| WPU fuel/frame | WPU-VM model cyc | e2e WPU-VM cyc | speedup VM '
              '| speedup native (bus-bound) | VM host ns |')
        print('|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|')
        for r in rows:
            print(f"| {r['mesh']} | {r['nv']}/{r['ne']} | {r['cpu65_cycles_frame']} "
                  f"| {r['bus_in']}+{r['bus_out']} | {r['bus65_cycles_frame']} "
                  f"| {r['fuel_frame_mean']:.0f} (max {r['fuel_frame_max']}) "
                  f"| {r['wpu_vm_model_a2_cycles']} | {r['e2e_wpu_vm_a2_cycles']} "
                  f"| {r['speedup_vm']}x | {r['speedup_native_bus_bound']}x "
                  f"| {r['vm_host_ns_frame']:.0f} |")
    print(f'\njson: {WORK / "bench_geom.json"}')


if __name__ == '__main__':
    main()
