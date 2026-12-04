#!/usr/bin/env bash
# Qualify standalone physical commissioning diagnostics images (hwprobe.po and
# maux-commish.po) across stock NMOS 6502 and enhanced 65C02 MAME 0.285 profiles.
#
# Produces machine-readable JSON report at build/reports/commissioning-qual.json.
# Explicitly distinguishes emulator verification from physical Apple IIe testing.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

OUT="$ROOT/build/emu/commish-qual"
REPORT="$ROOT/build/reports/commissioning-qual.json"
mkdir -p "$OUT" "$(dirname "$REPORT")"

# Ensure fresh images and tools
make -j4 tools commish-disks >/dev/null

# 1. Verify zflag-scan2 clean on cdiag.bin (repaired LLVM-MOS)
LLVM="${LLVM_MOS:-$ROOT/toolchains/.install/llvm-mos-repaired/bin}"
"$LLVM/llvm-objdump" -d "$ROOT/build/bin/maux-llvm/cdiag.bin.elf" > "$OUT/cdiag.dis"
python3 benchmarks/integ/zflag-scan2.py "$OUT/cdiag.dis" > "$OUT/cdiag-zflag.txt"
grep -q 'zflag-scan2: 0 hit(s)' "$OUT/cdiag-zflag.txt"
echo "CHECK zflag-scan2(cdiag): PASS (0 hits)"

# Locate optional scratch ROMs for NMOS apple2e and SSC slot 2 (never committed)
ROMEXTRA=""
ROMTEST="$OUT/romextra"
mkdir -p "$ROMTEST/apple2e" "$ROMTEST/a2ssc"
have_nmos_chr=0
have_ssc_rom=0
for cand in \
    "$ROOT/roms/downloads/reactivemicro/Apple IIe Video - Unenhanced - 342-0133-A - 2732.bin" \
    "$ROOT/../apple2-lab/roms/downloads/reactivemicro/Apple IIe Video - Unenhanced - 342-0133-A - 2732.bin" \
    "$ROOT/build/romtest-commish/apple2e/342-0133-a.chr"; do
    if [ -f "$cand" ]; then
        cp "$cand" "$ROMTEST/apple2e/342-0133-a.chr"
        have_nmos_chr=1
        break
    fi
done
for cand in \
    "$ROOT/build/romtest-net/a2ssc/341-0065-a.bin" \
    "$ROOT/build/romtest-commish/a2ssc/341-0065-a.bin" \
    "$ROOT/../apple2-lab-rc3-cont/build/romtest-net/a2ssc/341-0065-a.bin"; do
    if [ -f "$cand" ]; then
        cp "$cand" "$ROMTEST/a2ssc/341-0065-a.bin"
        have_ssc_rom=1
        break
    fi
done
ROMPATH="roms/mame;build/emu/commish-qual/romextra"

# 2. Stage 0: hwprobe.po on Enhanced 65C02 + 128K only (apple2ee, ext80)
MAME_ROMPATH="$ROMPATH" scripts/emu-run.sh -d apple2ee -p ext80 \
    -i build/disks/hwprobe.po -o "$OUT/hwprobe-enh-128k" -f 400
grep -q 'CPU=CMOS65C02 ROM=IIE_ENH' "$OUT/hwprobe-enh-128k/screen.txt"
grep -q 'RAM=128K_AUX BANKS=0001 HIGH=00' "$OUT/hwprobe-enh-128k/screen.txt"
grep -q 'MAUX_READY=NO NEED=RAMWORKS' "$OUT/hwprobe-enh-128k/screen.txt"
grep -q 'HWPROBE OK' "$OUT/hwprobe-enh-128k/screen.txt"
echo "CHECK hwprobe(apple2ee 128K ext80): PASS"

# 3. Stage 0: hwprobe.po on Enhanced 65C02 + 8 MiB RAMWorks (apple2ee, target)
MAME_ROMPATH="$ROMPATH" scripts/emu-run.sh -d apple2ee -p target \
    -i build/disks/hwprobe.po -o "$OUT/hwprobe-enh-rw" -f 400
grep -q 'CPU=CMOS65C02 ROM=IIE_ENH' "$OUT/hwprobe-enh-rw/screen.txt"
grep -q 'RAM=RAMWORKS BANKS=0080 HIGH=7F' "$OUT/hwprobe-enh-rw/screen.txt"
grep -q 'S7=SMARTPORT' "$OUT/hwprobe-enh-rw/screen.txt"
grep -q 'MAUX_READY=YES' "$OUT/hwprobe-enh-rw/screen.txt"
grep -q 'HWPROBE OK' "$OUT/hwprobe-enh-rw/screen.txt"
echo "CHECK hwprobe(apple2ee 8MiB rw3): PASS"

# 4. Stage 0: hwprobe.po with SSC in Slot 2 (if SSC ROM available locally)
ssc_hwprobe_status="SKIPPED_NO_SSC_ROM"
if [ "$have_ssc_rom" = 1 ]; then
    MAME_ROMPATH="$ROMPATH" scripts/emu-run.sh -d apple2ee -p romdump-test \
        -i build/disks/hwprobe.po -o "$OUT/hwprobe-enh-ssc" -f 400
    grep -q 'S2=SSC 38/18/01/31' "$OUT/hwprobe-enh-ssc/screen.txt"
    grep -q 'MAUX_READY=YES' "$OUT/hwprobe-enh-ssc/screen.txt"
    grep -q 'HWPROBE OK' "$OUT/hwprobe-enh-ssc/screen.txt"
    ssc_hwprobe_status="PASS"
    echo "CHECK hwprobe(apple2ee + SSC S2): PASS"
fi

# 5. Stage 0: hwprobe.sys diskless ($2000) on Stock Unenhanced NMOS 6502 (apple2e, 128K + SSC S3)
nmos_hwprobe_status="SKIPPED_NO_NMOS_ROM"
if [ "$have_nmos_chr" = 1 ] && [ "$have_ssc_rom" = 1 ]; then
    cat > "$OUT/run-nmos.lua" <<'LUA'
local frame = 0
local loaded = false
emu.register_frame_done(function()
  frame = frame + 1
  if frame == 90 and not loaded then
    loaded = true
    local cpu = manager.machine.devices[":maincpu"]
    local mem = cpu.spaces["program"]
    local f = io.open("build/bin/asm/hwprobe.sys", "rb")
    local data = f:read("*a")
    f:close()
    for i = 1, #data do
      mem:write_u8(0x2000 + i - 1, data:byte(i))
    end
    mem:write_u8(0xC00B, 0) -- enable external Slot 3 SSC ROM (POKE 49163,0)
    local sp = cpu.state["SP"].value
    mem:write_u8(0x0100 + sp, 0xFF)
    mem:write_u8(0x0100 + ((sp - 1) & 0xFF), 0x64)
    cpu.state["SP"].value = (sp - 2) & 0xFF
    cpu.state["PC"].value = 0x2000
  elseif frame == 180 then
    local mem = manager.machine.devices[":maincpu"].spaces["program"]
    local rows = {0x400,0x480,0x500,0x580,0x600,0x680,0x700,0x780,
                  0x428,0x4A8,0x528,0x5A8,0x628,0x6A8,0x728,0x7A8,
                  0x450,0x4D0,0x550,0x5D0,0x650,0x6D0,0x750,0x7D0}
    local out = io.open("build/emu/commish-qual/hwprobe-nmos-s3.txt", "w")
    for _, base in ipairs(rows) do
      local line = {}
      for c = 0, 39 do
        local b = mem:read_u8(base + c) & 0x7F
        if b < 32 or b > 126 then b = 32 end
        line[#line+1] = string.char(b)
      end
      out:write(table.concat(line) .. "\n")
    end
    out:close()
    manager.machine:exit()
  end
end)
LUA
    docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$ROOT:/work" -w /work apple2-lab:dev \
        mame apple2e -rompath "$ROMPATH" -aux ext80 -sl3 ssc -sl2 "" -sl4 "" -sl6 "" -sl7 "" \
        -video none -sound none -nothrottle -skip_gameinfo -nomouse -seconds_to_run 20 \
        -autoboot_script build/emu/commish-qual/run-nmos.lua > "$OUT/hwprobe-nmos.log" 2>&1
    grep -q 'CPU=NMOS6502 ROM=IIE_UNENH' "$OUT/hwprobe-nmos-s3.txt"
    grep -q 'RAM=128K_AUX BANKS=0001 HIGH=00' "$OUT/hwprobe-nmos-s3.txt"
    grep -q 'S3=SSC 38/18/01/31' "$OUT/hwprobe-nmos-s3.txt"
    grep -q 'MAUX_READY=NO NEED=65C02' "$OUT/hwprobe-nmos-s3.txt"
    grep -q 'HWPROBE OK' "$OUT/hwprobe-nmos-s3.txt"
    nmos_hwprobe_status="PASS"
    echo "CHECK hwprobe(stock NMOS apple2e 128K + SSC S3): PASS"
fi

# 6. Stage 1/2: maux-commish.po full non-destructive runner (msh /etc/commish.sh)
# Note: run directly on TTY (unredirected) because cpipeleak verifies oft==0!
MAME_ROMPATH="$ROMPATH" scripts/emu-run.sh -d apple2ee -p target \
    -i build/disks/maux-commish.po -o "$OUT/maux-commish-ro" -f 32000 -t 600 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=28000 \
    -k $'msh /etc/commish.sh\r'
"$ROOT/build/tools/a2screen" "$OUT/maux-commish-ro/snap.png" > "$OUT/maux-commish-ro.txt"
grep -q 'COMMISH_SUMMARY pass=8 fail=0 pool=80' "$OUT/maux-commish-ro.txt"
grep -q 'COMMISH OK' "$OUT/maux-commish-ro.txt"
echo "CHECK maux-commish.po (non-destructive 8-step suite): PASS"

# 7. Stage 1/2: maux-commish.po active SSC Slot 2 check (cdiag -s + netstat)
ssc_maux_status="SKIPPED_NO_SSC_ROM"
if [ "$have_ssc_rom" = 1 ]; then
    MAME_ROMPATH="$ROMPATH" scripts/emu-run.sh -d apple2ee -p romdump-test \
        -i build/disks/maux-commish.po -o "$OUT/maux-commish-ssc" -f 4200 \
        -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=2400 -e A2_SSC_IRQ=on \
        -k $'cdiag -s; netstat\r'
    "$ROOT/build/tools/a2screen" "$OUT/maux-commish-ssc/snap.png" > "$OUT/maux-commish-ssc.txt"
    grep -q 'SERIAL: slot=2' "$OUT/maux-commish-ssc.txt"
    grep -q 'CDIAG_KV status=OK pass=16 total=16' "$OUT/maux-commish-ssc.txt"
    grep -q 'CDIAG OK 16/16' "$OUT/maux-commish-ssc.txt"
    ssc_maux_status="PASS"
    echo "CHECK maux-commish.po (active SSC S2 cdiag -s + netstat): PASS"
fi

# 8. Emit machine-readable JSON qualification report
python3 - <<PY
import hashlib, json, os, re, time

def sha256(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()

def read_txt(p):
    return open(p, errors="replace").read() if os.path.exists(p) else ""

ro_txt = read_txt("$OUT/maux-commish-ro.txt")
ssc_txt = read_txt("$OUT/maux-commish-ssc.txt")
m_sum = re.search(r"COMMISH_SUMMARY\s+pass=(\d+)\s+fail=(\d+)\s+pool=(\d+)", ro_txt)
m_kv = re.search(r"CDIAG_KV\s+status=(\S+)\s+pass=(\d+)\s+total=(\d+)\s+timer=(\d+)\s+banks=(\d+)/(\d+)\s+pool=(\d+)\s+serial=(\S+)", ssc_txt)

rep = {
    "schema": "a2lab.commissioning_qualification.v1",
    "timestamp_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
    "verification_class": "mame-0.285-emulator",
    "physical_hardware_verified": False,
    "artifacts": {
        "hwprobe.sys": {"bytes": os.path.getsize("build/bin/asm/hwprobe.sys"), "sha256": sha256("build/bin/asm/hwprobe.sys")},
        "hwprobe.po": {"bytes": os.path.getsize("build/disks/hwprobe.po"), "sha256": sha256("build/disks/hwprobe.po")},
        "maux-commish.po": {"bytes": os.path.getsize("build/disks/maux-commish.po"), "sha256": sha256("build/disks/maux-commish.po")},
        "cdiag.bin": {"bytes": os.path.getsize("build/bin/maux-llvm/cdiag.bin"), "sha256": sha256("build/bin/maux-llvm/cdiag.bin")},
    },
    "checks": {
        "zflag_scan2_cdiag": "PASS (0 hits)",
        "hwprobe_apple2ee_128k_ext80": "PASS",
        "hwprobe_apple2ee_8mib_rw3": "PASS",
        "hwprobe_apple2ee_ssc_slot2": "$ssc_hwprobe_status",
        "hwprobe_stock_nmos_apple2e_128k_ssc_slot3": "$nmos_hwprobe_status",
        "maux_commish_nondestructive_8step": "PASS" if m_sum and m_sum.group(2) == "0" else "FAIL",
        "maux_commish_active_ssc_slot2": "$ssc_maux_status",
    },
    "parsed_results": {
        "commish_summary": {
            "pass": int(m_sum.group(1)) if m_sum else 0,
            "fail": int(m_sum.group(2)) if m_sum else -1,
            "pool_banks": int(m_sum.group(3)) if m_sum else -1,
        },
        "cdiag_ssc_kv": {
            "status": m_kv.group(1),
            "pass": int(m_kv.group(2)),
            "total": int(m_kv.group(3)),
            "timer_mode": int(m_kv.group(4)),
            "banks_free": int(m_kv.group(5)),
            "banks_total": int(m_kv.group(6)),
            "pool_total": int(m_kv.group(7)),
            "serial": m_kv.group(8),
        } if m_kv else None,
    },
}
with open("$REPORT", "w") as f:
    json.dump(rep, f, indent=2)
print("Wrote", "$REPORT")
PY
echo "test-commissioning-image: PASS"
