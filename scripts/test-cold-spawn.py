#!/usr/bin/env python3
"""Focused patch-0012 MAME tests; only use a disposable maux checkout.

Builds the existing sticky harness plus generated variants in --maux, copies
its carrier into each --out case, and runs Docker without network. Never
passes an input disk writable to MAME. No physical or integration gate.
Requires merlin32 on PATH and the checkout's provisioned a2til dependency.
Metadata fault cases deliberately alter returned GFI data in the emulator;
they are not claims about real storage fault behaviour.

A2-023/A2-026 additions (candidate kernel only unless noted):
  delete       real SYS_UNLINK of the executable after a warm tag (baseline ok)
  chtyp        real SYS_GFI + SYS_SFI to file type TXT, same mtime; the
               post-run disk is read back to prove the type changed (baseline ok)
  busy         parent holds the executable open for write, no park (baseline ok)
  poison       LZ_GFIOK=1 and LZ_STGMT=$A5A5A5A5 written at every spawn entry;
               the warm hit proves the tag uses the real C1 stamp
  poison-c1err the same poison plus a failed C1 on spawn 3: must stay untagged
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys


LUA = r'''
local cpu = manager.machine.devices[":maincpu"]
local mem = cpu.spaces["program"]
local s = __SYMS__
local mode = "__MODE__"
local spawns, cur, done, err, step, result = {}, nil, 0, 0, 0, {}
A2_COLD_TAPS = {} -- global: GC of a tap handle uninstalls it
local function cyc()
  return math.floor(manager.machine.time:as_double()*1021800+0.5)
end
local parks = {}
local function main()
  return mem:read_u8(0xC013)<128 and mem:read_u8(0xC014)<128
end
local function tap(addr, last, name, fn)
  A2_COLD_TAPS[#A2_COLD_TAPS+1] = mem:install_write_tap(addr,last,name,fn)
end
tap(s.K_CALLNUM,s.K_CALLNUM,"spawn",function(o,d,m)
  if main() and d==1 then
    cur={gfi=0,pre=0,open=0,read=0,warm=0,tags=0,gfi_cycles=0,stamp=0,pg=-1,ps=-1}
    spawns[#spawns+1]=cur
    if mode=="poison" or mode=="poison-c1err" then
      mem:write_u8(s.LZ_GFIOK,1)
      for i=0,3 do mem:write_u8(s.LZ_STGMT+i,0xA5) end
      cur.pg=mem:read_u8(s.LZ_GFIOK); cur.ps=mem:read_u8(s.LZ_STGMT)
    end
  end
  return d
end)
tap(s.K_BC_ERR,s.K_BC_ERR,"loader",function(o,d,m)
  local pc=cpu.state.PC.value
  if cur and main() and pc>=s.PRC_LD_FL_IMG and pc<s.PRC_LD_FL_IMG+4 then
    cur.loader=true
  end
  return d
end)
tap(s.LZ_WARM,s.LZ_WARM,"warm",function(o,d,m)
  if cur and main() then cur.warm=d end
  return d
end)
tap(s.LZ_STATE,s.LZ_STATE+s.LZ_SLOT_CNT-1,"tag",function(o,d,m)
  local pc=cpu.state.PC.value
  if cur and main() and d==1 and pc>=s.LZ_TAG and pc<s.LZ_MATCH then
    cur.tags=cur.tags+1
  end
  return d
end)
tap(s.K_PARK_CNT,s.K_PARK_CNT,"park",function(o,d,m)
  if cur and main() then
    local victim=mem:read_u8(s.PRC_VICT)
    parks[#parks+1]={spawn=#spawns,victim=victim,iobuf=mem:read_u8(s.OFT_IOBUF+victim)}
  end
  return d
end)
tap(s.K_NOSWITCH,s.K_NOSWITCH,"mli",function(o,d,m)
  if not cur or not main() then return d end
  local pc=cpu.state.PC.value
  local gfi=pc>=s.PMLI_GFI_CALL and pc<s.PMLI_GFI_CALL+17
  if d~=0 then
    if gfi then
      local key=cur.loader and "gfi" or "pre"
      cur[key]=cur[key]+1
      cur.start=cyc()
    elseif pc>=s.PMLI_OPN_CALL and pc<s.PMLI_OPN_CALL+17 then
      cur.open=cur.open+1
    elseif pc>=s.PMLI_RD_CALL and pc<s.PMLI_RD_CALL+22 then
      cur.read=cur.read+1
    end
  elseif gfi then
    cur.gfi_cycles=cur.gfi_cycles+cyc()-cur.start
    cur.stamp=0
    for i=0,3 do
      cur.stamp=cur.stamp+mem:read_u8(s.PML_GFI_PARMS+s.MLI_GFI_MDATE+i)*(256^i)
    end
    -- Hooks run after the actual GFI has succeeded, before its RTS.
    if (mode=="c1-error" or mode=="poison-c1err") and #spawns==3 and cur.loader then
      cpu.state.A.value=0x46
      cpu.state.P.value=cpu.state.P.value & 0xFD -- return Z clear
    elseif mode=="stale" and #spawns==2 then
      local a=s.PML_GFI_PARMS+s.MLI_GFI_MDATE
      mem:write_u8(a,mem:read_u8(a) ~ 1)
    elseif mode=="type-cold" or (mode=="type-warm" and #spawns==2) then
      mem:write_u8(s.PML_GFI_PARMS+s.MLI_GFI_ACC+1,4)
    elseif mode=="base-low" or mode=="base-high" then
      local base=mode=="base-low" and 0x07FF or s.PRC_BRK_LIM
      mem:write_u8(s.PML_GFI_PARMS+s.MLI_GFI_ATYPE,base & 255)
      mem:write_u8(s.PML_GFI_PARMS+s.MLI_GFI_ATYPE+1,base >> 8)
    end
  end
  return d
end)
tap(0x13F0,0x13F0,"done",function(o,d,m)
  if d==0xAA or d==0xEE then
    done=d; err=mem:read_u8(0x13F1); step=mem:read_u8(0x13F2)
    for i=0,10 do result[#result+1]=mem:read_u8(0x1300+i) end
  end
  return d
end)
local frames=0
emu.register_frame_done(function()
  frames=frames+1
  if done~=0 or frames==1800 then
    if done==0 then
      mem:write_u8(0xC073,1); mem:write_u8(0xC003,0)
      for i=0,10 do result[#result+1]=mem:read_u8(0x1300+i) end
      err=mem:read_u8(0x13F1); step=mem:read_u8(0x13F2)
    end
    local f=assert(io.open("/out/evidence.json","w"))
    f:write(string.format('{"pc":%d,',cpu.state.PC.value))
    f:write(string.format('"complete":%s,"done":%d,"error":%d,"step":%d,"result":[',
      done~=0 and "true" or "false",done,err,step))
    for i,v in ipairs(result) do f:write((i>1 and "," or "")..v) end
    f:write('],"spawns":[')
    for i,v in ipairs(spawns) do
      f:write(string.format('%s{"gfi":%d,"pre":%d,"open":%d,"read":%d,"warm":%d,"tags":%d,"gfi_cycles":%d,"stamp":%d,"poison_gfiok":%d,"poison_stgmt0":%d}',
        i>1 and "," or "",v.gfi,v.pre,v.open,v.read,v.warm,v.tags,v.gfi_cycles,v.stamp,v.pg,v.ps))
    end
    f:write('],"parks":[')
    for i,v in ipairs(parks) do
      f:write(string.format('%s{"spawn":%d,"victim":%d,"iobuf":%d}',
        i>1 and "," or "",v.spawn,v.victim,v.iobuf))
    end
    f:write(']}\n'); f:close(); manager.machine:exit()
  end
end)
'''

NAMES = '''K_CALLNUM K_BC_ERR PRC_LD_FL_IMG LZ_WARM LZ_STATE LZ_SLOT_CNT
LZ_TAG LZ_MATCH K_NOSWITCH PMLI_GFI_CALL PMLI_OPN_CALL PMLI_RD_CALL
PML_GFI_PARMS MLI_GFI_MDATE MLI_GFI_ACC MLI_GFI_ATYPE PRC_BRK_LIM
K_PARK_CNT PRC_VICT OFT_IOBUF'''.split()


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(cmd, log, cwd=None):
    log.with_suffix('.command.json').write_text(json.dumps({
        'argv': list(map(str, cmd)), 'cwd': str(cwd) if cwd else None,
    }, indent=2) + '\n')
    p = subprocess.run(cmd, cwd=cwd, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True, timeout=180)
    log.write_text('$ ' + ' '.join(map(str, cmd)) + '\n' + p.stdout)
    if p.returncode:
        raise RuntimeError(f'{cmd[0]} returned {p.returncode}: {log}')


POISON_NAMES = ['LZ_GFIOK', 'LZ_STGMT']


def symbols(listing, extra=()):
    text = listing.read_text()
    values = {}
    for n in list(NAMES) + list(extra):
        token = re.search(r'^\s*' + n + r'\s*=\s*(\S+)\s*$', text, re.M)[1].strip('{}')
        values[n] = int(token[1:], 16) if token.startswith('$') else int(token)
    return values


CHTYP = '''
* -- A2-023: real chtyp. GET_FILE_INFO then SET_FILE_INFO with
* -- file_type TXT ($04), same access/aux/mod date+time.
GFIP        equ   $10B0
SFIP        equ   $10D0
CHTYP_SCHILD
            lda   #$0A
            sta   GFIP
            lda   #<MLI_PATH
            sta   GFIP+1
            sta   SFIP+1
            lda   #>MLI_PATH
            sta   GFIP+2
            sta   SFIP+2
            lda   #<GFIP
            ldx   #>GFIP
            ldy   #SYS_GFI
            jsr   $FF00
            bcs   :err
            lda   #7
            sta   SFIP
            lda   GFIP+3
            sta   SFIP+3
            lda   #$04
            sta   SFIP+4
            lda   GFIP+5
            sta   SFIP+5
            lda   GFIP+6
            sta   SFIP+6
            stz   SFIP+7
            stz   SFIP+8
            stz   SFIP+9
            ldx   #3
:mt         lda   GFIP+10,x
            sta   SFIP+10,x
            dex
            bpl   :mt
            lda   #<SFIP
            ldx   #>SFIP
            ldy   #SYS_SFI
            jsr   $FF00
            bcs   :err
            clc
            rts
:err        sec
            rts
'''


def body_variant(body, mode):
    if mode in ('delete', 'chtyp'):
        p3s = body.index('            jsr   UNLK_SCHILD\n')
        crt = body.index('            jsr   CRT_SCHILD\n', p3s)
        cls = body.index(':clsok      lda   #5\n', p3s)
        if mode == 'delete':
            return body[:crt] + body[cls:]
        body = body[:p3s] + '            jsr   CHTYP_SCHILD\n            bcc   :clsok\n            jmp   P_ERR\n' + body[cls:]
        return body.replace('\nUNLK_SCHILD ', CHTYP + '\nUNLK_SCHILD ', 1)
    if mode == 'busy':
        body = body.replace('* -- Phase 1: cold spawn', '            jsr   OPN_SCHILD_WR\n            bcc   BUSY_OK\n            jmp   P_ERR\nBUSY_OK\n* -- Phase 1: cold spawn', 1)
        return body.replace('* -- Phase 2: warm spawn', '            lda   #3\n            jsr   CLOSE_FD\n\n* -- Phase 2: warm spawn', 1)
    if mode == 'inplace':
        start = body.index('            jsr   UNLK_SCHILD\n')
        end = body.index(':crtok      lda   #7\n', start)
        body = body[:start] + body[end:]
    if mode == 'relative':
        pos = body.index('\nSPAWN_SCHILD\n')
        body = body[:pos] + body[pos:].replace(
            'SPAWN_SCHILD\n', '''SPAWN_SCHILD
            ldx   #6
:rel        lda   RELPATH,x
            sta   SPAWN_PATH,x
            dex
            bpl   :rel
''', 1)
        body = body.replace('PAR_PROC_LEN equ', 'RELPATH     asc   "SCHILD"\n            dfb   0\n\nPAR_PROC_LEN equ')
    if mode == 'park':
        setup = '            jsr   OPN_SCHILD_WR\n            bcs   PARK_ERR\n'
        # Four resident buffers: target first (oldest), then F1..F3.
        for i in range(1, 4):
            setup += f'''            lda   #12
            sta   MLI_PATH
            lda   #'F'
            sta   MLI_PATH+11
            lda   #'{i}'
            sta   MLI_PATH+12
            jsr   OPN_SCHILD_WR
            bcs   PARK_ERR
'''
        setup += '            jsr   SETUP_PATHS\n            bra   PARK_OK\nPARK_ERR    jmp   P_ERR\nPARK_OK\n'
        body = body.replace('* -- Phase 1: cold spawn', setup + '\n* -- Phase 1: cold spawn', 1)
        close = ''.join(f'            lda   #{i}\n            jsr   CLOSE_FD\n' for i in range(3, 7))
        body = body.replace('* -- Phase 2: warm spawn', close + '\n* -- Phase 2: warm spawn', 1)
    return body


def check(ev, mode, baseline):
    assert ev['complete'], 'incomplete emulator run'
    rows = ev['spawns']
    cold = 2 if baseline else 1
    if mode == 'delete':
        assert (ev['done'], ev['error'], ev['step']) == (0xEE, 0x46, 10), ev
        assert [r['warm'] for r in rows] == [0, 1, 0] and [r['tags'] for r in rows] == [1, 0, 0], ev
        assert [r['gfi'] for r in rows] == [cold, 0, 1] and rows[2]['open'] == 1, ev
        assert ev['schild_after'] is None, ev
        return
    if mode == 'chtyp':
        assert (ev['done'], ev['error'], ev['step']) == (0xEE, 0xEB, 10), ev
        assert [r['warm'] for r in rows] == [0, 1, 0] and [r['tags'] for r in rows] == [1, 0, 0], ev
        assert rows[2]['pre'] == 0 and rows[2]['open'] == 0 and rows[2]['gfi'] == 1, ev
        assert ev['schild_after']['type'] == 4 and ev['schild_after']['aux_type'] == 0x2000, ev
        return
    if mode == 'busy':
        assert (ev['done'], ev['error'], ev['step']) == (0xEE, 0x50, 1), ev
        assert len(rows) == 1 and rows[0]['tags'] == 0 and rows[0]['warm'] == 0, ev
        return
    if mode.startswith('poison'):
        assert not baseline, 'poison cases are candidate-only'
        assert all(r['poison_gfiok'] == 1 and r['poison_stgmt0'] == 0xA5 for r in rows), ev
        mode = 'c1-error' if mode == 'poison-c1err' else 'normal'
    if mode.startswith('type-') or mode.startswith('base-'):
        assert ev['done'] == 0xEE, ev
        assert ev['error'] == (0xEB if mode.startswith('type-') else 0xE1), ev
        assert ev['step'] == (3 if mode == 'type-warm' else 1), ev
        assert ev['spawns'][-1]['open'] == 0, ev
        assert ev['spawns'][-1]['tags'] == 0, ev
        if mode == 'type-warm':
            assert ev['spawns'][-1]['pre'] == 1, ev
        return
    assert ev['done'] == 0xAA and ev['error'] == 0, ev
    assert [ev['result'][i] for i in (3, 6, 10)] == [0x55, 0x55, 0x77], ev
    rows = ev['spawns']
    assert len(rows) == 3, ev
    warm = [0, 0 if mode in ('relative', 'stale', 'park') else 1, 0]
    assert [r['warm'] for r in rows] == warm, ev
    pre = [0, 1 if mode not in ('relative', 'park') else 0, 0]
    assert [r['pre'] for r in rows] == pre, ev
    cold = 2 if baseline and mode != 'relative' else 1
    assert [r['gfi'] for r in rows] == [1 if mode == 'park' else cold, 0 if warm[1] else cold, cold], ev
    if mode == 'inplace':
        assert rows[0]['stamp'] == rows[2]['stamp'], 'rewrite must keep the same raw mtime'
    tags = [1, 0 if warm[1] else 1, 0 if mode == 'c1-error' else 1]
    if mode == 'relative':
        tags = [0, 0, 0]
    if mode == 'park':
        tags = [0, 1, 1]
        assert ev['parks'] == [{'spawn': 1, 'victim': 1, 'iobuf': 0}], ev
    assert [r['tags'] for r in rows] == tags, ev
    if warm[1]:
        assert rows[1]['open'] == rows[1]['read'] == 0, ev
    assert rows[0]['open'] == rows[2]['open'] == 1, ev


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--maux', type=Path, required=True, help='disposable checkout')
    ap.add_argument('--roms', type=Path, required=True)
    ap.add_argument('--out', type=Path, required=True, help='new output directory')
    ap.add_argument('--baseline', action='store_true', help='expect RC4 two cold GFIs')
    ap.add_argument('--cases', default='normal,relative,inplace,park,stale,type-cold,type-warm,base-low,base-high,c1-error,delete,chtyp,busy,poison,poison-c1err')
    args = ap.parse_args()
    allowed = set(ap.get_default('cases').split(','))
    if not set(args.cases.split(',')) <= allowed:
        ap.error('--cases contains an unsupported case')
    if args.baseline and {'c1-error', 'poison', 'poison-c1err'} & set(args.cases.split(',')):
        ap.error('c1-error and poison cases need the candidate kernel')
    root, out = args.maux.resolve(), args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    # Dependency inputs must be a private copy, not a canonical checkout link.
    sys.path.insert(0, str(next((root / '.deps/venv/lib').glob('python*/site-packages'))))
    sys.path.insert(0, str(root / 'scripts'))
    from a2til import prodos
    import vpath  # noqa: F401 -- installs virtual-root handling
    run(['make', 'build/fchild.bin'], out / 'build-child.log', root)
    manifest = (root / 'src/test/stickytest.s').read_text()
    body = (root / 'src/test/stickytestb.s').read_text()
    summary = {'maux_head': subprocess.check_output(['git', '-C', str(root), 'rev-parse', 'HEAD'], text=True).strip(),
               'baseline': args.baseline, 'cases': {}, 'failures': []}
    for mode in args.cases.split(','):
        case = out / mode
        case.mkdir()
        # Generated fixtures never overwrite upstream's sticky source or binary.
        (root / 'src/test/coldprobe.s').write_text(manifest.replace('MAUXSTICKY.SYSTEM', 'COLDPROBE.SYSTEM').replace('stickytestb.s', 'coldprobeb.s'))
        (root / 'src/test/coldprobeb.s').write_text(body_variant(body, mode))
        run(['merlin32', '-v1', 'src/test/coldprobe.s'], case / 'assemble.log', root)
        binary = root / 'build/COLDPROBE.SYSTEM'
        listing = root / 'build/COLDPROBE.SYSTEM_Output.txt'
        shutil.copy2(binary, case / binary.name)
        shutil.copy2(listing, case / listing.name)
        syms = symbols(listing, POISON_NAMES if mode.startswith('poison') else ())
        image = case / 'disk.hdv'
        shutil.copyfile(root / 'vendor/prodos-basic.po', image)
        prodos.mount(str(image))
        vol = '/mnt/MAUX'
        def remove(path, entry):
            if entry.is_dir():
                for child in list(prodos.scandir(path)):
                    remove(path + '/' + child.name, child)
                prodos.rmdir(path)
            else:
                prodos.remove(path)
        for entry in list(prodos.scandir(vol)):
            if entry.name.upper() != 'PRODOS':
                remove(vol + '/' + entry.name, entry)
        prodos.write(vol + '/PRODOS', (root / 'vendor/ProDOS-2.4.bin').read_bytes(), file_type=0xFF, aux_type=0x2000, overwrite=True)
        prodos.write(vol + '/MAUX.SYSTEM', binary.read_bytes(), file_type=0xFF, aux_type=0x2000)
        prodos.write(vol + '/SCHILD', (root / 'build/fchild.bin').read_bytes(), file_type=6, aux_type=0x2000)
        for i in range(1, 4):
            prodos.write(vol + f'/F{i}', b'x', file_type=4, aux_type=0)
        prodos.unmount('MAUX')
        input_hash = sha(image)
        (case / 'probe.lua').write_text(LUA.replace('__SYMS__', '{' + ','.join(f'{k}={v}' for k, v in syms.items()) + '}').replace('__MODE__', mode))
        cmd = ['docker', 'run', '--rm', '--network', 'none', '-u', f'{os.getuid()}:{os.getgid()}', '-e', 'HOME=/tmp',
               '-v', f'{args.roms.resolve()}:/roms:ro', '-v', f'{case}:/out', 'apple2-lab:dev',
               'mame', 'apple2ee', '-rompath', '/roms', '-aux', 'rw3', '-sl2', '', '-sl4', 'mockingboard',
               '-sl6', '', '-sl7', 'a2sd', '-hard', '/out/disk.hdv', '-video', 'none', '-sound', 'none',
               '-nothrottle', '-skip_gameinfo', '-nomouse', '-cfg_directory', '/out/cfg',
               '-seconds_to_run', '90', '-autoboot_script', '/out/probe.lua']
        run(cmd, case / 'mame.log')
        ev = json.loads((case / 'evidence.json').read_text())
        ev.update(input_disk_sha256=input_hash, output_disk_sha256=sha(image), system_sha256=sha(binary))
        prodos.mount(str(image))
        try:
            hit = [e for e in prodos.scandir(vol) if e.name.upper() == 'SCHILD']
            ev['schild_after'] = {'type': hit[0].type, 'aux_type': hit[0].aux_type} if hit else None
        finally:
            prodos.unmount('MAUX')
        try:
            check(ev, mode, args.baseline)
            ev['passed'] = True
        except AssertionError as e:
            ev['passed'] = False
            summary['failures'].append(mode)
            print(f'FAIL {mode}: {e}', file=sys.stderr)
        (case / 'evidence.json').write_text(json.dumps(ev, indent=2) + '\n')
        summary['cases'][mode] = ev
        print(('PASS' if ev['passed'] else 'FAIL') + ' ' + mode)
    (out / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')
    return bool(summary['failures'])


if __name__ == '__main__':
    sys.exit(main())
