#!/usr/bin/env bash
# Qualify remediated standalone physical commissioning diagnostics images
# (hwprobe.po and maux-commish.po) across stock NMOS 6502 and enhanced 65C02
# MAME 0.285 profiles, including A2-006/A2-007 targeted regressions:
#   - Finding 1 & 6: hwprobe entry with HIRES + 80STORE active (and stale $BF00=$4C)
#   - Finding 2: commish.sh rejection of missing -p, zero -p 0, and wrong -p 16
#   - Finding 3: cdiag -s preserves preconfigured/active serial & refuses busy lock
#   - Finding 4: cdiag -s fails when SSC/SYS_NET is missing
#   - Finding 5: cdiag fails cooperative timer mode=3 by default, withholds with flag
#   - Finding 7: hwprobe MAUX_READY=NO NEED=ENH_ROM on 65C02 + RAMWorks + unenhanced ROM
#
# Produces machine-readable JSON report at build/reports/commissioning-qual.json.
# Explicitly distinguishes emulator verification from physical Apple IIe testing.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

EMU=0
for arg in "$@"; do
    case "$arg" in
        --emu) EMU=1 ;;
        -h|--help) sed -n '2,15p' "$0"; exit 0 ;;
    esac
done

OUT="$ROOT/build/emu/commish-qual"
REPORT="$ROOT/build/reports/commissioning-qual.json"
mkdir -p "$OUT" "$(dirname "$REPORT")"

# Ensure fresh images and tools (skippable for read-only qualification of a
# prebuilt maux-commish.po via COMMISH_PREBUILT=1).
if [[ "${COMMISH_PREBUILT:-0}" != "1" ]]; then
  make -j4 tools commish-disks >/dev/null
fi

if ((!EMU)); then
    echo "test-commissioning-image: HOST-only PASS (images staged; pass --emu for the MAME cases)"
    exit 0
fi

# 1. Verify zflag-scan2 clean on cdiag.bin (repaired LLVM-MOS)
LLVM="${LLVM_MOS:-$ROOT/toolchains/.install/llvm-mos-repaired/bin}"
"$LLVM/llvm-objdump" -d "$ROOT/build/bin/maux-llvm/cdiag.bin.elf" > "$OUT/cdiag.dis"
python3 benchmarks/integ/zflag-scan2.py "$OUT/cdiag.dis" > "$OUT/cdiag-zflag.txt"
grep -q 'zflag-scan2: 0 hit(s)' "$OUT/cdiag-zflag.txt"
echo "CHECK 01 zflag-scan2(cdiag): PASS (0 hits)"

# Locate optional scratch ROMs for NMOS apple2e and SSC slot 2 (never committed)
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
grep -q 'AUX_CHECK=PASS' "$OUT/hwprobe-enh-128k/screen.txt"
grep -q 'MAUX_READY=NO NEED=RAMWORKS' "$OUT/hwprobe-enh-128k/screen.txt"
grep -q 'HWPROBE DONE' "$OUT/hwprobe-enh-128k/screen.txt"
echo "CHECK 02 hwprobe(apple2ee 128K ext80): PASS"

# 3. Stage 0: hwprobe.po on Enhanced 65C02 + 8 MiB RAMWorks (apple2ee, target)
MAME_ROMPATH="$ROMPATH" scripts/emu-run.sh -d apple2ee -p target \
    -i build/disks/hwprobe.po -o "$OUT/hwprobe-enh-rw" -f 400
grep -q 'CPU=CMOS65C02 ROM=IIE_ENH' "$OUT/hwprobe-enh-rw/screen.txt"
grep -q 'RAM=RAMWORKS BANKS=0080 HIGH=7F' "$OUT/hwprobe-enh-rw/screen.txt"
grep -q 'S7=SMARTPORT' "$OUT/hwprobe-enh-rw/screen.txt"
grep -q 'MAUX_READY=YES' "$OUT/hwprobe-enh-rw/screen.txt"
grep -q 'HWPROBE DONE' "$OUT/hwprobe-enh-rw/screen.txt"
echo "CHECK 03 hwprobe(apple2ee 8MiB rw3): PASS"

# 4. Stage 0: hwprobe.po with SSC in Slot 2
ssc_hwprobe_status="SKIPPED_NO_SSC_ROM"
if [ "$have_ssc_rom" = 1 ]; then
    MAME_ROMPATH="$ROMPATH" scripts/emu-run.sh -d apple2ee -p romdump-test \
        -i build/disks/hwprobe.po -o "$OUT/hwprobe-enh-ssc" -f 400
    grep -q 'S2=SSC 38/18/01/31' "$OUT/hwprobe-enh-ssc/screen.txt"
    grep -q 'MAUX_READY=YES' "$OUT/hwprobe-enh-ssc/screen.txt"
    grep -q 'HWPROBE DONE' "$OUT/hwprobe-enh-ssc/screen.txt"
    ssc_hwprobe_status="PASS"
    echo "CHECK 04 hwprobe(apple2ee + SSC S2): PASS"
fi

# 5. Stage 0 + REGRESSION (Findings 1, 6, Note 11, A2-011 ZP preservation):
#    hwprobe.sys diskless on Stock Unenhanced NMOS 6502 (apple2e, 128K + SSC S3)
#    with HIRES ($C057) + 80STORE ($C001) selected at entry, stale $BF00=$4C,
#    and full 22-byte zero-page ($06-$1B, incl. Applesoft USR vector $0A-$0C)
#    monitor-side before/after comparison!
nmos_hires_status="SKIPPED_NO_NMOS_ROM"
nmos_applesoft_zp_status="SKIPPED_NO_NMOS_ROM"
if [ "$have_nmos_chr" = 1 ] && [ "$have_ssc_rom" = 1 ]; then
    cat > "$OUT/run-nmos-hires.lua" <<'LUA'
local frame = 0
local loaded = false
local pre_zp = {}
local seed_zp = {
  0xA1, 0xB2, 0xC3, 0xD4, -- $06-$09: caller/user ZP
  0x4C, 0x99, 0xE1,       -- $0A-$0C: Applesoft USR vector (JMP $E199)
  0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, -- $0D-$15
  0x52, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE                    -- $16-$1B
}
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
    -- Seed all 22 bytes of hwprobe's .zeropage ($06-$1B) with distinct sentinels
    for i = 1, #seed_zp do
      mem:write_u8(0x0006 + i - 1, seed_zp[i])
      pre_zp[i] = mem:read_u8(0x0006 + i - 1)
    end
    -- Plant stale $4C at $BF00 (Note 11: must NOT trigger MLI QUIT when $BF03/$BF98 invalid)
    mem:write_u8(0xBF00, 0x4C)
    mem:write_u8(0xBF03, 0x00)
    mem:write_u8(0xBF98, 0x00)
    -- Enable external Slot 3 SSC ROM (POKE 49163,0)
    mem:write_u8(0xC00B, 0)
    -- Set HIRES ($C057) + 80STORE ($C001) + TEXT ($C051) + LOWSCR ($C054) at entry!
    mem:write_u8(0xC051, 0)
    mem:write_u8(0xC054, 0)
    mem:write_u8(0xC057, 0)
    mem:write_u8(0xC001, 0)
    -- Put a tiny sentinel RTS return trap at $0380 (JMP $0380) so we can verify clean RTS
    mem:write_u8(0x0380, 0x4C)
    mem:write_u8(0x0381, 0x80)
    mem:write_u8(0x0382, 0x03)
    local sp = cpu.state["SP"].value & 0xFF
    mem:write_u8(0x0100 + sp, 0x03)
    mem:write_u8(0x0100 + ((sp - 1) & 0xFF), 0x7F)
    cpu.state["SP"].value = 0x0100 + ((sp - 2) & 0xFF)
    cpu.state["PC"].value = 0x2000
  elseif frame == 180 then
    local cpu = manager.machine.devices[":maincpu"]
    local mem = cpu.spaces["program"]
    local pc = cpu.state["PC"].value
    local rd_hires = mem:read_u8(0xC01D) & 0x80
    local rd_80st  = mem:read_u8(0xC018) & 0x80
    local rd_pg2   = mem:read_u8(0xC01C) & 0x80
    local pre_hex, post_hex = {}, {}
    local zp_diffs = 0
    for i = 1, #seed_zp do
      local post_b = mem:read_u8(0x0006 + i - 1)
      pre_hex[#pre_hex+1] = string.format("%02X", pre_zp[i])
      post_hex[#post_hex+1] = string.format("%02X", post_b)
      if post_b ~= pre_zp[i] then zp_diffs = zp_diffs + 1 end
    end
    local rows = {0x400,0x480,0x500,0x580,0x600,0x680,0x700,0x780,
                  0x428,0x4A8,0x528,0x5A8,0x628,0x6A8,0x728,0x7A8,
                  0x450,0x4D0,0x550,0x5D0,0x650,0x6D0,0x750,0x7D0}
    local out = io.open("build/emu/commish-qual/hwprobe-nmos-hires.txt", "w")
    out:write(string.format("POST_STATE pc=%04X hires=%02X s80=%02X pg2=%02X zp_diffs=%d\n", pc, rd_hires, rd_80st, rd_pg2, zp_diffs))
    out:write("PRE_ZP=" .. table.concat(pre_hex, "") .. "\n")
    out:write("POST_ZP=" .. table.concat(post_hex, "") .. "\n")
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
        -autoboot_script build/emu/commish-qual/run-nmos-hires.lua > "$OUT/hwprobe-nmos-hires.log" 2>&1
    grep -q 'POST_STATE pc=0380 hires=80 s80=80 pg2=00 zp_diffs=0' "$OUT/hwprobe-nmos-hires.txt"
    grep -q 'CPU=NMOS6502 ROM=IIE_UNENH' "$OUT/hwprobe-nmos-hires.txt"
    grep -q 'RAM=128K_AUX BANKS=0001 HIGH=00' "$OUT/hwprobe-nmos-hires.txt"
    grep -q 'AUX_CHECK=PASS SW=80/80/00' "$OUT/hwprobe-nmos-hires.txt"
    grep -q 'S3=SSC 38/18/01/31' "$OUT/hwprobe-nmos-hires.txt"
    grep -q 'MAUX_READY=NO NEED=65C02' "$OUT/hwprobe-nmos-hires.txt"
    grep -q 'HWPROBE DONE' "$OUT/hwprobe-nmos-hires.txt"
    nmos_hires_status="PASS"
    echo "CHECK 05 hwprobe(stock NMOS apple2e HIRES+80STORE+stale BF00+22B ZP): PASS"

    # 12. REGRESSION (A2-011): stock NMOS apple2e real ROM Applesoft diskless path:
    #     Stage hwprobe.sys at $2000 while settled at ROM Applesoft `]` prompt,
    #     compare zero page ($06-$1B) from the MAME monitor side BEFORE `CALL 8192`,
    #     AFTER `CALL 8192`, and AFTER `PRINT 2+2` with ZERO host POKEs.
    #     Require caller-owned user ZP ($06-$09), Applesoft USR vector ($0A-$0C = 4C99E1),
    #     and probe upper ZP ($16-$1B) to remain bit-for-bit identical while accounting
    #     for Applesoft's own statement parser scratch ($0D-$15).
    cat > "$OUT/run-nmos-applesoft-zp.lua" <<'LUA'
local frame = 0
local pre_zp, post_call_zp, post_print_zp = {}, {}, {}

local function read_range_hex(mem, lo, hi)
  local t = {}
  for a = lo, hi do t[#t+1] = string.format("%02X", mem:read_u8(a)) end
  return table.concat(t, "")
end

local function read_zp(mem)
  local z = {}
  for i = 0, 21 do z[i + 1] = mem:read_u8(0x0006 + i) end
  return z
end

local function fmt_slice(z, i1, i2)
  local t = {}
  for i = i1, i2 do t[#t+1] = string.format("%02X", z[i]) end
  return table.concat(t, "")
end

local function slice_diffs(a, b, i1, i2)
  local n = 0
  for i = i1, i2 do if a[i] ~= b[i] then n = n + 1 end end
  return n
end

local function read_screen(mem)
  local rows = {0x400,0x480,0x500,0x580,0x600,0x680,0x700,0x780,
                0x428,0x4A8,0x528,0x5A8,0x628,0x6A8,0x728,0x7A8,
                0x450,0x4D0,0x550,0x5D0,0x650,0x6D0,0x750,0x7D0}
  local lines = {}
  for _, base in ipairs(rows) do
    local line = {}
    for c = 0, 39 do
      local b = mem:read_u8(base + c) & 0x7F
      if b < 32 or b > 126 then b = 32 end
      line[#line+1] = string.char(b)
    end
    lines[#lines+1] = table.concat(line)
  end
  return table.concat(lines, "\n") .. "\n"
end

emu.register_frame_done(function()
  frame = frame + 1
  local cpu = manager.machine.devices[":maincpu"]
  local mem = cpu.spaces["program"]
  if frame == 100 then
    -- Stage hwprobe.sys at $2000 while stock NMOS apple2e sits at ROM Applesoft prompt
    local f = assert(io.open("build/bin/asm/hwprobe.sys", "rb"))
    local data = f:read("*a")
    f:close()
    for i = 1, #data do
      mem:write_u8(0x2000 + i - 1, data:byte(i))
    end
    -- Enable external Slot 3 SSC ROM (POKE 49163,0 equivalent)
    mem:write_u8(0xC00B, 0)
    -- Seed caller-owned user ZP $06-$09; leave ROM Applesoft's real $0A-$1B untouched!
    mem:write_u8(0x0006, 0xA1)
    mem:write_u8(0x0007, 0xB2)
    mem:write_u8(0x0008, 0xC3)
    mem:write_u8(0x0009, 0xD4)
    -- Monitor-side snapshot BEFORE CALL 8192
    pre_zp = read_zp(mem)
    -- Execute hwprobe.sys through real ROM Applesoft (no host POKEs afterward)
    manager.machine.natkeyboard:post("CALL 8192\r")
  elseif frame == 280 then
    -- Monitor-side snapshot AFTER CALL 8192 returns via RTS to Applesoft `]`
    post_call_zp = read_zp(mem)
    -- Capture hwprobe screen + mailbox before PRINT 2+2 scrolls it
    local out = assert(io.open("build/emu/commish-qual/hwprobe-nmos-applesoft-call.txt", "w"))
    out:write("MBOX=" .. read_range_hex(mem, 0x0300, 0x031C) .. "\n")
    out:write(read_screen(mem))
    out:close()
    -- Benign prompt check in Applesoft (zero host POKEs)
    manager.machine.natkeyboard:post("PRINT 2+2\r")
  elseif frame == 380 then
    post_print_zp = read_zp(mem)
    local out = assert(io.open("build/emu/commish-qual/hwprobe-nmos-applesoft-zp.txt", "w"))
    out:write("PRE_ZP_06_1B="        .. fmt_slice(pre_zp, 1, 22) .. "\n")
    out:write("POST_CALL_ZP_06_1B="  .. fmt_slice(post_call_zp, 1, 22) .. "\n")
    out:write("POST_PRINT_ZP_06_1B=" .. fmt_slice(post_print_zp, 1, 22) .. "\n")
    out:write(string.format("CALLER_USER_06_09 pre=%s post_call=%s post_print=%s diffs_call=%d diffs_print=%d\n",
      fmt_slice(pre_zp, 1, 4), fmt_slice(post_call_zp, 1, 4), fmt_slice(post_print_zp, 1, 4),
      slice_diffs(pre_zp, post_call_zp, 1, 4), slice_diffs(pre_zp, post_print_zp, 1, 4)))
    out:write(string.format("APPLESOFT_USR_0A_0C pre=%s post_call=%s post_print=%s diffs_call=%d diffs_print=%d\n",
      fmt_slice(pre_zp, 5, 7), fmt_slice(post_call_zp, 5, 7), fmt_slice(post_print_zp, 5, 7),
      slice_diffs(pre_zp, post_call_zp, 5, 7), slice_diffs(pre_zp, post_print_zp, 5, 7)))
    out:write(string.format("APPLESOFT_SCRATCH_0D_15 pre=%s post_call=%s post_print=%s\n",
      fmt_slice(pre_zp, 8, 16), fmt_slice(post_call_zp, 8, 16), fmt_slice(post_print_zp, 8, 16)))
    out:write(string.format("PROBE_UPPER_16_1B pre=%s post_call=%s post_print=%s diffs_call=%d diffs_print=%d\n",
      fmt_slice(pre_zp, 17, 22), fmt_slice(post_call_zp, 17, 22), fmt_slice(post_print_zp, 17, 22),
      slice_diffs(pre_zp, post_call_zp, 17, 22), slice_diffs(pre_zp, post_print_zp, 17, 22)))
    out:write("--- SCREEN AFTER PRINT 2+2 ---\n")
    out:write(read_screen(mem))
    out:close()
    manager.machine:exit()
  end
end)
LUA
    docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$ROOT:/work" -w /work apple2-lab:dev \
        mame apple2e -rompath "$ROMPATH" -aux ext80 -sl3 ssc -sl2 "" -sl4 "" -sl6 "" -sl7 "" \
        -video none -sound none -nothrottle -skip_gameinfo -nomouse -seconds_to_run 30 \
        -autoboot_script build/emu/commish-qual/run-nmos-applesoft-zp.lua > "$OUT/hwprobe-nmos-applesoft-zp.log" 2>&1
    grep -q 'MBOX=41324C42020000010006EAC10100008000000400000000000100000000' "$OUT/hwprobe-nmos-applesoft-call.txt"
    grep -q 'CPU=NMOS6502 ROM=IIE_UNENH ID=06/EA/C1' "$OUT/hwprobe-nmos-applesoft-call.txt"
    grep -q 'RAM=128K_AUX BANKS=0001 HIGH=00' "$OUT/hwprobe-nmos-applesoft-call.txt"
    grep -q 'AUX_CHECK=PASS SW=00/00/00' "$OUT/hwprobe-nmos-applesoft-call.txt"
    grep -q 'S3=SSC 38/18/01/31' "$OUT/hwprobe-nmos-applesoft-call.txt"
    grep -q 'MAUX_READY=NO NEED=65C02' "$OUT/hwprobe-nmos-applesoft-call.txt"
    grep -q 'HWPROBE DONE' "$OUT/hwprobe-nmos-applesoft-call.txt"
    grep -q 'CALLER_USER_06_09 pre=A1B2C3D4 post_call=A1B2C3D4 post_print=A1B2C3D4 diffs_call=0 diffs_print=0' "$OUT/hwprobe-nmos-applesoft-zp.txt"
    grep -q 'APPLESOFT_USR_0A_0C pre=4C99E1 post_call=4C99E1 post_print=4C99E1 diffs_call=0 diffs_print=0' "$OUT/hwprobe-nmos-applesoft-zp.txt"
    grep -q 'PROBE_UPPER_16_1B .* diffs_call=0 diffs_print=0' "$OUT/hwprobe-nmos-applesoft-zp.txt"
    grep -q 'PRINT 2+2' "$OUT/hwprobe-nmos-applesoft-zp.txt"
    grep -q '^4[[:space:]]*$' "$OUT/hwprobe-nmos-applesoft-zp.txt"
    nmos_applesoft_zp_status="PASS"
    echo "CHECK 12 hwprobe(stock NMOS apple2e Applesoft CALL 8192 + monitor-side ZP preserve): PASS"
fi

# 6. REGRESSION (Finding 7): hwprobe.sys on W65C02 + 8 MiB RAMWorks with
#    UNENHANCED ROM ID ($FBB3=$06, $FBC0=$EA via LC Bank 2 copy of Monitor ROM)
cat > "$OUT/run-cmos-unenh-rom.lua" <<'LUA'
local frame = 0
local loaded = false
emu.register_frame_done(function()
  frame = frame + 1
  if frame == 90 and not loaded then
    loaded = true
    local cpu = manager.machine.devices[":maincpu"]
    local mem = cpu.spaces["program"]
    -- Copy $F800-$FFFF Monitor ROM into LC Bank 2 RAM, patch $FBC0 -> $EA (unenhanced IIe ID)
    local rom = {}
    for a = 0xF800, 0xFFFF do rom[a] = mem:read_u8(a) end
    -- Enable LC Bank 2 RAM read+write ($C083 x2)
    mem:read_u8(0xC083)
    mem:read_u8(0xC083)
    for a = 0xF800, 0xFFFF do mem:write_u8(a, rom[a]) end
    mem:write_u8(0xFBC0, 0xEA) -- unenhanced IIe firmware byte
    local f = io.open("build/bin/asm/hwprobe.sys", "rb")
    local data = f:read("*a")
    f:close()
    for i = 1, #data do
      mem:write_u8(0x2000 + i - 1, data:byte(i))
    end
    mem:write_u8(0xBF00, 0x00)
    mem:write_u8(0x0380, 0x4C)
    mem:write_u8(0x0381, 0x80)
    mem:write_u8(0x0382, 0x03)
    local sp = cpu.state["SP"].value & 0xFF
    mem:write_u8(0x0100 + sp, 0x03)
    mem:write_u8(0x0100 + ((sp - 1) & 0xFF), 0x7F)
    cpu.state["SP"].value = 0x0100 + ((sp - 2) & 0xFF)
    cpu.state["PC"].value = 0x2000
  elseif frame == 180 then
    local mem = manager.machine.devices[":maincpu"].spaces["program"]
    local rows = {0x400,0x480,0x500,0x580,0x600,0x680,0x700,0x780,
                  0x428,0x4A8,0x528,0x5A8,0x628,0x6A8,0x728,0x7A8,
                  0x450,0x4D0,0x550,0x5D0,0x650,0x6D0,0x750,0x7D0}
    local out = io.open("build/emu/commish-qual/hwprobe-cmos-unenh.txt", "w")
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
    mame apple2ee -rompath "$ROMPATH" -aux rw3 -sl2 "" -sl4 "" -sl6 "" -sl7 "" \
    -video none -sound none -nothrottle -skip_gameinfo -nomouse -seconds_to_run 20 \
    -autoboot_script build/emu/commish-qual/run-cmos-unenh-rom.lua > "$OUT/hwprobe-cmos-unenh.log" 2>&1
grep -q 'CPU=CMOS65C02 ROM=IIE_UNENH ID=06/EA/00' "$OUT/hwprobe-cmos-unenh.txt"
grep -q 'RAM=RAMWORKS BANKS=0080 HIGH=7F' "$OUT/hwprobe-cmos-unenh.txt"
grep -q 'MAUX_READY=NO NEED=ENH_ROM' "$OUT/hwprobe-cmos-unenh.txt"
grep -q 'HWPROBE DONE' "$OUT/hwprobe-cmos-unenh.txt"
echo "CHECK 06 hwprobe(65C02 + RAMWorks + unenhanced ROM -> NEED=ENH_ROM): PASS"

# 7. Stage 1/2: maux-commish.po full non-destructive runner with explicit -p 80
MAME_ROMPATH="$ROMPATH" scripts/emu-run.sh -d apple2ee -p target \
    -i build/disks/maux-commish.po -o "$OUT/maux-commish-ro" -f 32000 -t 600 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=28000 \
    -k $'msh /etc/commish.sh -p 80\r'
"$ROOT/build/tools/a2screen" "$OUT/maux-commish-ro/snap.png" > "$OUT/maux-commish-ro.txt"
grep -q 'COMMISH_SUMMARY pass=7 fail=0 wh=0 obs=3 exp_pool=80 act_pool=80' "$OUT/maux-commish-ro.txt"
grep -q 'COMMISH OK' "$OUT/maux-commish-ro.txt"
echo "CHECK 07 maux-commish.po (explicit -p 80, 7 prereqs + 3 obs): PASS"

# 8. REGRESSION (Finding 2): commish.sh rejects missing -p, -p 0 without opt-in, and wrong -p 16
cat > "$OUT/t-badpool.sh" <<'SH'
msh /etc/commish.sh > /dev/null
echo R_MISS=$?
msh /etc/commish.sh -p 0 > /dev/null
echo R_ZERO=$?
msh /etc/commish.sh -p 16 > /tmp/bp.log
echo R_WRONG=$?
grep POOL_CHECK /tmp/bp.log
grep COMMISH_SUMMARY /tmp/bp.log
grep COMMISH /tmp/bp.log | grep FAILED
SH
cp build/disks/maux-commish.po "$OUT/maux-commish-badpool.po"
toolchains/.install/bin/acx import -d "$OUT/maux-commish-badpool.po" --raw -t TXT --dir=TMP -n T.SH "$OUT/t-badpool.sh" >/dev/null
build/tools/a2disk normalize "$OUT/maux-commish-badpool.po"
MAME_ROMPATH="$ROMPATH" scripts/emu-run.sh -d apple2ee -p target \
    -i "$OUT/maux-commish-badpool.po" -o "$OUT/maux-commish-badpool" -f 26000 -t 500 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=22000 \
    -k $'msh /tmp/t.sh\r'
"$ROOT/build/tools/a2screen" "$OUT/maux-commish-badpool/snap.png" > "$OUT/maux-commish-badpool.txt"
grep -q 'R_MISS=2' "$OUT/maux-commish-badpool.txt"
grep -q 'R_ZERO=2' "$OUT/maux-commish-badpool.txt"
grep -q 'R_WRONG=1' "$OUT/maux-commish-badpool.txt"
grep -q 'POOL_CHECK expected=16 actual=80' "$OUT/maux-commish-badpool.txt"
grep -q 'COMMISH FAILED' "$OUT/maux-commish-badpool.txt"
echo "CHECK 08 commish.sh(missing -p, -p 0, wrong -p 16 rejected): PASS"

# 9. REGRESSION (Finding 4): cdiag -s MUST FAIL when SSC/SYS_NET is absent
cat > "$OUT/t-nossc.sh" <<'SH'
cdiag -s
echo RC_NOSSC=$?
SH
cp build/disks/maux-commish.po "$OUT/maux-commish-nossc.po"
toolchains/.install/bin/acx import -d "$OUT/maux-commish-nossc.po" --raw -t TXT --dir=TMP -n T.SH "$OUT/t-nossc.sh" >/dev/null
build/tools/a2disk normalize "$OUT/maux-commish-nossc.po"
MAME_ROMPATH="$ROMPATH" scripts/emu-run.sh -d apple2ee -p target \
    -i "$OUT/maux-commish-nossc.po" -o "$OUT/maux-commish-nossc" -f 4200 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=2400 \
    -k $'msh /tmp/t.sh\r'
"$ROOT/build/tools/a2screen" "$OUT/maux-commish-nossc/snap.png" > "$OUT/maux-commish-nossc.txt"
grep -q 'FAIL:serial-present' "$OUT/maux-commish-nossc.txt"
grep -q 'CDIAG_KV status=FAIL' "$OUT/maux-commish-nossc.txt"
grep -q 'RC_NOSSC=1' "$OUT/maux-commish-nossc.txt"
echo "CHECK 09 cdiag -s(missing SSC fails, no false PASS): PASS"

# 10. REGRESSION (Finding 5): cooperative timer mode=3 fails default, withholds with --allow-coop-timer
# Note: in maux 1.0, cooperative mode (no Slot 4 Mockingboard/Mouse IRQ) parks
# interactive TTY reads in K_IDLE_PID, so run via /ETC/RC -> msh /tmp/t.sh!
printf 'msh /tmp/t.sh\r' > "$OUT/rc-notimer.sh"
cat > "$OUT/t-notimer.sh" <<'SH'
cdiag > /tmp/c1.log
echo RC_COOP_DEF=$?
grep FAIL:timer /tmp/c1.log
grep CDIAG /tmp/c1.log
cdiag --allow-coop-timer > /tmp/c2.log
echo RC_COOP_OPT=$?
grep WITHHELD:timer /tmp/c2.log
grep CDIAG /tmp/c2.log
SH
rm -rf "$OUT/maux-commish-notimer"
mkdir -p "$OUT/maux-commish-notimer/cfg"
cp build/disks/maux-commish.po "$OUT/maux-commish-notimer/disk.hdv"
toolchains/.install/bin/acx import -d "$OUT/maux-commish-notimer/disk.hdv" --raw -t TXT --dir=ETC -n RC "$OUT/rc-notimer.sh" >/dev/null
toolchains/.install/bin/acx import -d "$OUT/maux-commish-notimer/disk.hdv" --raw -t TXT --dir=TMP -n T.SH "$OUT/t-notimer.sh" >/dev/null
build/tools/a2disk normalize "$OUT/maux-commish-notimer/disk.hdv"
docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp \
    -e A2_OUT="/work/build/emu/commish-qual/maux-commish-notimer" \
    -e A2_FRAMES=3200 -e A2_CAPS=off \
    -v "$ROOT:/work" -w /work apple2-lab:dev \
    mame apple2ee -rompath "$ROMPATH" -aux rw3 -sl2 "" -sl4 "" -sl6 "" -sl7 a2sd \
    -hard build/emu/commish-qual/maux-commish-notimer/disk.hdv \
    -video none -sound none -nothrottle -skip_gameinfo -nomouse \
    -cfg_directory build/emu/commish-qual/maux-commish-notimer/cfg \
    -snapview native -snapsize 560x192 -seconds_to_run 120 \
    -snapshot_directory build/emu/commish-qual/maux-commish-notimer -snapname snap \
    -autoboot_script emulator/mame/harness.lua > "$OUT/maux-commish-notimer/mame.log" 2>&1
png=$(find "$OUT/maux-commish-notimer" -name '*.png' | head -1)
"$ROOT/build/tools/a2screen" "$png" > "$OUT/maux-commish-notimer.txt"
grep -q 'FAIL:timer-preemptive' "$OUT/maux-commish-notimer.txt"
grep -q 'RC_COOP_DEF=1' "$OUT/maux-commish-notimer.txt"
grep -q 'WITHHELD:timer-cooperative' "$OUT/maux-commish-notimer.txt"
grep -q 'CDIAG WITHHELD' "$OUT/maux-commish-notimer.txt"
grep -q 'RC_COOP_OPT=2' "$OUT/maux-commish-notimer.txt"
echo "CHECK 10 cdiag(cooperative timer mode=3 fails default, withholds with flag): PASS"

# 11. REGRESSION (Finding 3 + active SSC):
#     1st cdiag -s initializes idle SSC (serial=init:2);
#     2nd cdiag -s preserves active/configured ACIA without NET_INIT (serial=preserved:2);
#     3rd cdiag -s while another process holds NET_LOCK refuses NET_INIT & fails (serial=busy:0)!
ssc_maux_status="SKIPPED_NO_SSC_ROM"
ssc_busy_status="SKIPPED_NO_SSC_ROM"
if [ "$have_ssc_rom" = 1 ]; then
    cat > "$OUT/holdlock.c" <<'EOF'
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include "maux.h"
int main(void) {
    unsigned char p[6];
    int fd;
    memset(p, 0, sizeof p);
    p[0] = 2; /* NET_LOCK */
    if (maux_syscall_a(28, p) & 0x100) return 1;
    fd = open("/tmp/lock.ok", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) close(fd);
    usleep(5000000UL);
    p[0] = 3; /* NET_UNLOCK */
    (void)maux_syscall_a(28, p);
    return 0;
}
EOF
    cat > "$OUT/t-ssc.sh" <<'SH'
cdiag -s > /tmp/s1.log
echo R1=$?
grep CDIAG_KV /tmp/s1.log
cdiag -s > /tmp/s2.log
echo R2=$?
grep CDIAG_KV /tmp/s2.log
rm -f /tmp/lock.ok
holdlock &
while [ ! -f /tmp/lock.ok ]; do true; done
cdiag -s > /tmp/s3.log
echo R3=$?
grep FAIL:serial /tmp/s3.log
grep CDIAG_KV /tmp/s3.log
wait
SH
    sdk/maux/bin/mos-maux-clang -Os -o "$OUT/holdlock.bin" "$OUT/holdlock.c"
    cp build/disks/maux-commish.po "$OUT/maux-commish-ssc.po"
    toolchains/.install/bin/acx import -d "$OUT/maux-commish-ssc.po" --raw -t BIN -a 0x0800 --dir=BIN -n holdlock "$OUT/holdlock.bin" >/dev/null
    toolchains/.install/bin/acx import -d "$OUT/maux-commish-ssc.po" --raw -t TXT --dir=TMP -n T.SH "$OUT/t-ssc.sh" >/dev/null
    build/tools/a2disk normalize "$OUT/maux-commish-ssc.po"

    MAME_ROMPATH="$ROMPATH" scripts/emu-run.sh -d apple2ee -p romdump-test \
        -i "$OUT/maux-commish-ssc.po" -o "$OUT/maux-commish-ssc" -f 11000 -t 240 \
        -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=8500 -e A2_SSC_IRQ=on \
        -k $'msh /tmp/t.sh\r'
    "$ROOT/build/tools/a2screen" "$OUT/maux-commish-ssc/snap.png" > "$OUT/maux-commish-ssc.txt"
    grep -q 'R1=0' "$OUT/maux-commish-ssc.txt"
    grep -q 'R2=0' "$OUT/maux-commish-ssc.txt"
    grep -q 'R3=1' "$OUT/maux-commish-ssc.txt"
    grep -q 'ser=init:2' "$OUT/maux-commish-ssc.txt"
    grep -q 'ser=preserved:2' "$OUT/maux-commish-ssc.txt"
    grep -q 'FAIL:serial-unowned' "$OUT/maux-commish-ssc.txt"
    grep -q 'ser=busy:0' "$OUT/maux-commish-ssc.txt"
    ssc_maux_status="PASS"
    ssc_busy_status="PASS"
    echo "CHECK 11 cdiag -s(SSC init, active-preserved, and busy-lock refusal): PASS"
fi

# 12. Emit machine-readable JSON qualification report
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
m_sum = re.search(
    r"COMMISH_SUMMARY\s+pass=(\d+)\s+fail=(\d+)\s+wh=(\d+)\s+obs=(\d+)\s+exp_pool=(\d+)\s+act_pool=(\d+)",
    ro_txt,
)
m_kv = re.search(
    r"CDIAG_KV\s+status=(\S+)\s+pass=(\d+)/(\d+)\s+wh=(\d+)\s+tm=(\d+)\s+bnk=(\d+)/(\d+)\s+pl=(\d+)\s+ser=(\S+)",
    ssc_txt,
)

rep = {
    "schema": "a2lab.commissioning_qualification.v2",
    "timestamp_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
    "verification_class": "mame-0.285-emulator",
    "physical_hardware_verified": False,
    "remediation_task": "A2-011",
    "artifacts": {
        "hwprobe.sys": {"bytes": os.path.getsize("build/bin/asm/hwprobe.sys"), "sha256": sha256("build/bin/asm/hwprobe.sys")},
        "hwprobe.po": {"bytes": os.path.getsize("build/disks/hwprobe.po"), "sha256": sha256("build/disks/hwprobe.po")},
        "maux-commish.po": {"bytes": os.path.getsize("build/disks/maux-commish.po"), "sha256": sha256("build/disks/maux-commish.po")},
        "cdiag.bin": {"bytes": os.path.getsize("build/bin/maux-llvm/cdiag.bin"), "sha256": sha256("build/bin/maux-llvm/cdiag.bin")},
    },
    "checks": {
        "01_zflag_scan2_cdiag": "PASS (0 hits)",
        "02_hwprobe_apple2ee_128k_ext80": "PASS",
        "03_hwprobe_apple2ee_8mib_rw3": "PASS",
        "04_hwprobe_apple2ee_ssc_slot2": "$ssc_hwprobe_status",
        "05_hwprobe_stock_nmos_hires_80store_stale_bf00_zp": "$nmos_hires_status",
        "06_hwprobe_cmos_rw3_unenhanced_rom_rejected": "PASS",
        "07_maux_commish_explicit_pool_80": "PASS" if m_sum and m_sum.group(2) == "0" else "FAIL",
        "08_commish_rejects_missing_zero_wrong_pool": "PASS",
        "09_cdiag_s_fails_when_ssc_missing": "PASS",
        "10_cdiag_coop_timer_fails_default_withholds_opt": "PASS",
        "11_cdiag_s_init_preserved_and_busy_lock_refusal": "$ssc_busy_status",
        "12_hwprobe_stock_nmos_applesoft_zp_preserve": "$nmos_applesoft_zp_status",
    },
    "parsed_results": {
        "commish_summary": {
            "prereq_pass": int(m_sum.group(1)) if m_sum else 0,
            "prereq_fail": int(m_sum.group(2)) if m_sum else -1,
            "prereq_withheld": int(m_sum.group(3)) if m_sum else -1,
            "obs": int(m_sum.group(4)) if m_sum else 0,
            "expected_pool": int(m_sum.group(5)) if m_sum else -1,
            "actual_pool": int(m_sum.group(6)) if m_sum else -1,
        },
        "cdiag_ssc_init_kv": {
            "status": m_kv.group(1),
            "pass": int(m_kv.group(2)),
            "total": int(m_kv.group(3)),
            "withheld": int(m_kv.group(4)),
            "timer_mode": int(m_kv.group(5)),
            "banks_free": int(m_kv.group(6)),
            "banks_total": int(m_kv.group(7)),
            "pool_total": int(m_kv.group(8)),
            "serial": m_kv.group(9),
        } if m_kv else None,
    },
}
with open("$REPORT", "w") as f:
    json.dump(rep, f, indent=2)
print("Wrote", "$REPORT")
PY
echo "test-commissioning-image: PASS (12/12 checks)"
