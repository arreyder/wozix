#!/usr/bin/env python3
# a2-host-only: yes
"""A2-3342: dedicated cmdsim tests for the A2-3128 SYS_GFI CMDSIM_BINDIR
fallback gate (CMDSIM-01) and SYS_WAITJOB initial state (CMDSIM-02).

Runs tiny hand-assembled 65C02 guest programs under the cmdsim harness
(os/maux/direct/test/cmdsim.c on vrEmu6502).  No shipped /bin tools are
involved: the guests issue the syscalls directly (JSR $FF00, Y=call).

SYS_GFI probe guest (call $C4): for each raw path, records
[ret_a, parm+7 storage_type] (storage pre-seeded $EE).  With
CMDSIM_BINDIR pointing at a dir containing a regular file `cmp` and a
directory `dircmd`, only exact /bin/<basename> probes (case-insensitive)
may resolve to the bindir file; /tmp/cmp, bare cmp, /bin/., /bin/..,
/bin/, / and missing names must all be $44, and /bin/dircmd (a host
directory) must not resolve either.

SYS_WAITJOB guest (call 19): records pid A before any spawn (want 0),
after SYS_SPAWN of a child that exits 7 (want pid 1, kind {0,7}), and
once more after consumption (want 0).
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CC65 = ROOT / "toolchains" / ".install" / "cc65" / "bin"

LD_CFG = """
MEMORY { RAM: start = $0800, size = $E800, type = rw; }
SEGMENTS { CODE: load = RAM, type = rw; }
"""

GFI_GUEST = r"""
        .segment "CODE"
start:
@loop:
        lda idx
        asl a
        tay
        lda ptab,y
        sta parm+1
        lda ptab+1,y
        sta parm+2
        lda #$EE
        sta parm+7
        lda #<parm
        ldx #>parm
        ldy #$C4
        jsr $FF00
        sta reta
        lda parm+7
        sta retst
        lda outn
        tay
        lda reta
        sta outbuf,y
        iny
        lda retst
        sta outbuf,y
        iny
        tya
        sta outn
        inc idx
        lda idx
        cmp #11
        bne @loop
        lda #1
        sta wparm+1
        lda #<outbuf
        sta wparm+2
        lda #>outbuf
        sta wparm+3
        lda outn
        sta wparm+4
        lda #0
        sta wparm+5
        lda #<wparm
        ldx #>wparm
        ldy #$CB
        jsr $FF00
        lda #<estatus
        ldx #>estatus
        ldy #2
        jsr $FF00
@hang:  jmp @hang
parm:   .byte $C4
        .res 15
wparm:  .res 8
estatus:.byte 0
idx:    .byte 0
outn:   .byte 0
reta:   .byte 0
retst:  .byte 0
outbuf: .res 32
ptab:   .word n1,n2,n3,n4,n5,n6,n7,n8,n9,n10,n11
n1:     .byte 8, "/BIN/Cmp"
n2:     .byte 8, "/bin/cmp"
n3:     .byte 8, "/tmp/cmp"
n4:     .byte 3, "cmp"
n5:     .byte 6, "/bin/."
n6:     .byte 7, "/bin/.."
n7:     .byte 5, "/bin/"
n8:     .byte 1, "/"
n9:     .byte 16, "/bin/nosuchtoolx"
n10:    .byte 8, "/BIN/CMP"
n11:    .byte 12, "/bin/dircmd"
"""

WAITJOB_GUEST = r"""
        .segment "CODE"
start:
        jsr waitjob1
        ; SYS_SPAWN child (argv0=/bin/child), record A
        lda #<sparm
        ldx #>sparm
        ldy #1
        jsr $FF00
        jsr append_a
        jsr waitjob1
        lda kindbuf
        jsr append_a
        lda kindbuf+1
        jsr append_a
        jsr waitjob1
        ; SYS_WRITE outbuf -> fd 1
        lda #1
        sta wparm+1
        lda #<outbuf
        sta wparm+2
        lda #>outbuf
        sta wparm+3
        lda outn
        sta wparm+4
        lda #0
        sta wparm+5
        lda #<wparm
        ldx #>wparm
        ldy #$CB
        jsr $FF00
        lda #<estatus
        ldx #>estatus
        ldy #2
        jsr $FF00
@hang:  jmp @hang
; SYS_WAITJOB once; appends A (pid). kindbuf pre-seeded $EE.
waitjob1:
        lda #$EE
        sta kindbuf
        sta kindbuf+1
        lda #<wjparm
        ldx #>wjparm
        ldy #19
        jsr $FF00
        ; fall through to append_a with A = pid
append_a:
        ldy outn
        sta outbuf,y
        iny
        sty outn
        rts
wjparm: .word kindbuf
        .word 0
kindbuf:.res 4
sparm:  .word childpath
        .word argvlist
        .word 0
        .word 0
argvlist: .word childpath
        .word 0
childpath: .asciiz "/bin/child"
wparm:  .res 8
estatus:.byte 0
outn:   .byte 0
outbuf: .res 32
"""

CHILD_GUEST = r"""
        .segment "CODE"
start:
        lda #7
        sta estatus
        lda #<estatus
        ldx #>estatus
        ldy #2
        jsr $FF00
@hang:  jmp @hang
estatus:.byte 0
"""

GFI_WANT = bytes([
    0x00, 0x01,   # /BIN/Cmp  -> bindir regular file
    0x00, 0x01,   # /bin/cmp  -> bindir regular file
    0x44, 0xEE,   # /tmp/cmp  -> gated out
    0x44, 0xEE,   # cmp       -> gated out (no /bin/ prefix)
    0x44, 0xEE,   # /bin/.    -> gated out
    0x44, 0xEE,   # /bin/..   -> gated out
    0x44, 0xEE,   # /bin/     -> gated out (empty basename)
    0x44, 0xEE,   # /         -> gated out
    0x44, 0xEE,   # /bin/nosuchtoolx -> stat fails
    0x00, 0x01,   # /BIN/CMP  -> bindir regular file
    0x44, 0xEE,   # /bin/dircmd -> host directory, not S_ISREG
])
WAITJOB_WANT = bytes([0x00, 0x01, 0x01, 0x00, 0x07, 0x00])


def assemble(tmp, name, src):
    sp = tmp / (name + ".s")
    sp.write_text(src)
    cfg = tmp / "prog.cfg"
    cfg.write_text(LD_CFG)
    obj = tmp / (name + ".o")
    out = tmp / (name + ".bin")
    subprocess.run([str(CC65 / "ca65"), "-o", str(obj), str(sp)], check=True,
                   capture_output=True, text=True)
    subprocess.run([str(CC65 / "ld65"), "-C", str(cfg), "-o", str(out), str(obj)],
                   check=True, capture_output=True, text=True)
    return out


def run_guest(harness, prog, bindir, tmp, tag):
    d = tmp / tag
    d.mkdir()
    (d / "in").write_bytes(b"")
    env = dict(os.environ)
    env["CMDSIM_BINDIR"] = str(bindir)
    r = subprocess.run([str(harness), str(prog), str(d / "in"), str(d / "out"),
                        str(d / "err"), "20000000"],
                       capture_output=True, timeout=120, env=env)
    out = (d / "out").read_bytes() if (d / "out").exists() else b""
    err = (d / "err").read_bytes() if (d / "err").exists() else b""
    if r.returncode != 0:
        raise AssertionError("%s: cmdsim exit %d stderr=%r" % (tag, r.returncode, err[:300]))
    return out


def main():
    tmp = Path(tempfile.mkdtemp(prefix="cmdsim-gfi-waitjob-"))
    harness = tmp / "cmdsim"
    vr = ROOT / "tools/vendor/vrEmu6502/src"
    subprocess.run(["gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
                    "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
                    "-I", str(vr), "-o", str(harness),
                    str(ROOT / "os/maux/direct/test/cmdsim.c"),
                    str(vr / "vrEmu6502.c")], check=True)
    bindir = tmp / "bindir"
    bindir.mkdir()
    (bindir / "cmp").write_bytes(b"CMDSIM-BINDIR-DUMMY")
    (bindir / "dircmd").mkdir()
    (bindir / "child").write_bytes(assemble(tmp, "child", CHILD_GUEST).read_bytes())
    gfi = assemble(tmp, "gfi", GFI_GUEST)
    wj = assemble(tmp, "waitjob", WAITJOB_GUEST)
    fails = 0
    got = run_guest(harness, gfi, bindir, tmp, "gfi")
    if got != GFI_WANT:
        fails += 1
        print("FAIL SYS_GFI bindir gate:\n  got  %s\n  want %s" % (got.hex(), GFI_WANT.hex()))
    else:
        print("PASS SYS_GFI bindir gate (11 probes)")
    got = run_guest(harness, wj, bindir, tmp, "waitjob")
    if got != WAITJOB_WANT:
        fails += 1
        print("FAIL SYS_WAITJOB lifecycle:\n  got  %s\n  want %s" % (got.hex(), WAITJOB_WANT.hex()))
    else:
        print("PASS SYS_WAITJOB lifecycle (pre-spawn 0, post-spawn pid1/status7, consumed 0)")
    print("test-a2-3342-cmdsim-gfi-waitjob: %s" % ("PASS" if not fails else "FAIL"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
