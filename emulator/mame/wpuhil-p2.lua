-- wpuhil-p2.lua — A2-2020 HIL Phase P2: 65C02 guest transactions through the
-- slot 6 tap (wpuhil.lua) to cmd/a2wpuhil and its backend (the host_cdc_daemon
-- twin, or the real RP2350 on /dev/ttyACM0).
--
-- Lua only stages bytes in guest RAM and scores results. PC is set once; the
-- resident routine at $0300 then waits for go flag $02F7 before each step
-- (re-setting PC per step lost the jump in A2-2020 boot 1). Every slot access
-- is made by that 65C02 routine:
--   TX: send $02F0/$02F1 bytes from $1000 through STA $C0E6 (one tap each)
--   RX: while LDA $C0E8 (RXCNT) != 0: LDA $C0E7 (RX pop) -> STA ($FC),Y at $2000
--   then $02F3 = RXCNT after TX, $02F4/5 = end ptr, $02F6 = STATUS, $02F2 = $A5.
-- Steps: PING, CAPS, ECHO 255, crc32.wpu LOAD_BEGIN/CHUNK/END + EXEC on
-- "123456789" (0xCBF43926 read back from guest RAM $2008), bad-CRC FAULT +
-- resync PING, allowlist-refused type $31, final PING.
--
-- Env: A2_WPUHIL_DIR (bridge FIFO dir), A2_WPUHIL_MODS (dir with crc32.wpu),
-- A2_WPUHIL_OUT (result file, default $A2_WPUHIL_DIR/p2-result.txt).
local hil = dofile("emulator/mame/wpuhil.lua")
assert(hil, "A2_WPUHIL_DIR not set")
local mods = assert(os.getenv("A2_WPUHIL_MODS"), "A2_WPUHIL_MODS not set")
local outp = os.getenv("A2_WPUHIL_OUT") or (os.getenv("A2_WPUHIL_DIR") .. "/p2-result.txt")
local cpu = manager.machine.devices[":maincpu"]
local mem = cpu.spaces["program"]

local function crc16(t)
  local c = 0xFFFF
  for _, b in ipairs(t) do
    c = c ~ (b << 8)
    for _ = 1, 8 do
      if c & 0x8000 ~= 0 then c = ((c << 1) ~ 0x1021) & 0xFFFF else c = (c << 1) & 0xFFFF end
    end
  end
  return c
end
local function frame(t, seq, payload)
  payload = payload or {}
  local f = {0x57, 0x50, 0x01, t, seq, 0x00, #payload & 0xFF, #payload >> 8}
  for _, b in ipairs(payload) do f[#f + 1] = b end
  local c = crc16(f)
  f[#f + 1], f[#f + 2] = c & 0xFF, c >> 8
  return f
end
local function u16(t, v) t[#t + 1] = v & 0xFF; t[#t + 1] = (v >> 8) & 0xFF end
local function u32(t, v) u16(t, v & 0xFFFF); u16(t, (v >> 16) & 0xFFFF) end

local fh = assert(io.open(mods .. "/crc32.wpu", "rb"))
local img = fh:read("a"); fh:close()
local function rd32(s, i) local a, b, c, d = s:byte(i + 1, i + 4); return a | b << 8 | c << 16 | d << 24 end
local modid = rd32(img, 8)

-- step = {name, frame, check(type, seq, st, payload) -> ok}
local steps, seq = {}, 0x10
local function nxt() seq = (seq + 1) & 0xFF; return seq end
local function add(name, f, chk) steps[#steps + 1] = {name = name, f = f, chk = chk} end
local function okst(want) return function(t, s, st) return (want == nil or t == want) and st == 0 end end
add("PING", frame(0x01, nxt()), okst(0x81))
add("CAPS", frame(0x02, nxt()), function(t, s, st, p) return t == 0x82 and st == 0 and #p >= 20 and p[1] == 0x01 and p[2] == 0x00 end)
local echo = {}
for i = 0, 254 do echo[#echo + 1] = (i * 7 + 3) & 0xFF end
add("ECHO 255", frame(0x03, nxt(), echo), function(t, s, st, p)
  if t ~= 0x83 or st ~= 0 or #p ~= #echo then return false end
  for i = 1, #echo do if p[i] ~= echo[i] then return false end end
  return true
end)
local lb = {}; u32(lb, modid); u16(lb, #img)
add("LOAD_BEGIN", frame(0x20, nxt(), lb), okst())
for off = 0, #img - 1, 64 do
  local c = {}; u16(c, off)
  for i = off + 1, math.min(off + 64, #img) do c[#c + 1] = img:byte(i) end
  add(string.format("LOAD_CHUNK @%d", off), frame(0x21, nxt(), c), okst())
end
add("LOAD_END", frame(0x22, nxt()), okst())
local ex = {}; u32(ex, modid); u16(ex, 9); u16(ex, 0)
for i = 1, 9 do ex[#ex + 1] = ("123456789"):byte(i) end
local crc_step = #steps + 1
add("EXEC crc32", frame(0x23, nxt(), ex), function(t, s, st, p)
  return st == 0 and #p >= 4 and (p[1] | p[2] << 8 | p[3] << 16 | p[4] << 24) == 0xCBF43926
end)
local bad = frame(0x01, 0x42); bad[#bad] = bad[#bad] ~ 0xFF
add("NEG bad-CRC", bad, function(t, s, st) return t == 0xF0 and st == 0x05 end)
add("PING resync", frame(0x01, nxt()), okst(0x81))
add("NEG refused 0x31", frame(0x31, nxt(), {1, 2, 3}), function(t, s, st) return t == 0xF0 and st == 0xE0 end)
add("PING final", frame(0x01, nxt()), okst(0x81))

local prog = {
  0x78,                         -- 0300 SEI
  0xAD, 0xF7, 0x02,             -- 0301 wait: LDA $02F7         go flag (set by Lua)
  0xF0, 0xFB,                   -- 0304 BEQ wait
  0x9C, 0xF7, 0x02,             -- 0306 STZ $02F7
  0xA9, 0x00, 0x85, 0xFA,       -- 0301 LDA #0 / STA $FA
  0xA9, 0x10, 0x85, 0xFB,       -- 0305 LDA #$10 / STA $FB      src = $1000
  0xAD, 0xF0, 0x02, 0x85, 0xF8, -- 0309 LDA $02F0 / STA $F8
  0xAD, 0xF1, 0x02, 0x85, 0xF9, -- 030E LDA $02F1 / STA $F9     count
  0xA5, 0xF8, 0x05, 0xF9,       -- 0313 txloop: LDA $F8 / ORA $F9
  0xF0, 0x18,                   -- 0317 BEQ txdone ($0331)
  0xA0, 0x00,                   -- 0319 LDY #0
  0xB1, 0xFA,                   -- 031B LDA ($FA),Y
  0x8D, 0xE6, 0xC0,             -- 031D STA $C0E6               TX
  0xE6, 0xFA, 0xD0, 0x02,       -- 0320 INC $FA / BNE +2
  0xE6, 0xFB,                   -- 0324 INC $FB
  0xA5, 0xF8, 0xD0, 0x02,       -- 0326 LDA $F8 / BNE +2
  0xC6, 0xF9,                   -- 032A DEC $F9
  0xC6, 0xF8,                   -- 032C DEC $F8
  0x4C, 0x1B, 0x03,             -- 032E JMP txloop ($031B)
  0xAD, 0xE8, 0xC0,             -- 0331 txdone: LDA $C0E8       RXCNT
  0x8D, 0xF3, 0x02,             -- 0334 STA $02F3
  0xA9, 0x00, 0x85, 0xFC,       -- 0337 LDA #0 / STA $FC
  0xA9, 0x20, 0x85, 0xFD,       -- 033B LDA #$20 / STA $FD      dst = $2000
  0xAD, 0xE8, 0xC0,             -- 033F rxloop: LDA $C0E8
  0xF0, 0x0F,                   -- 0342 BEQ rxdone ($0353)
  0xA0, 0x00,                   -- 0344 LDY #0
  0xAD, 0xE7, 0xC0,             -- 0346 LDA $C0E7               RX pop
  0x91, 0xFC,                   -- 0349 STA ($FC),Y
  0xE6, 0xFC, 0xD0, 0xF0,       -- 034B INC $FC / BNE rxloop
  0xE6, 0xFD,                   -- 034F INC $FD
  0x80, 0xEC,                   -- 0351 BRA rxloop
  0xA5, 0xFC, 0x8D, 0xF4, 0x02, -- 0353 rxdone: LDA $FC / STA $02F4
  0xA5, 0xFD, 0x8D, 0xF5, 0x02, -- 0358 LDA $FD / STA $02F5
  0xAD, 0xE4, 0xC0,             -- 035D LDA $C0E4               STATUS
  0x8D, 0xF6, 0x02,             -- 0360 STA $02F6
  0xA9, 0xA5, 0x8D, 0xF2, 0x02, -- 0363 LDA #$A5 / STA $02F2     done
  0x4C, 0x01, 0x03,             -- 0368 JMP wait ($0301)
}
assert(0x02FF + #prog == 0x0372, "routine layout")

local out = assert(io.open(outp, "w"))
local function log(s) print("wpuhil-p2: " .. s); out:write(s, "\n"); out:flush() end

local frame_no, cur, fails, armed = 0, 0, 0, false
local function arm(i)
  local f = steps[i].f
  for k, b in ipairs(f) do mem:write_u8(0x0FFF + k, b) end
  mem:write_u8(0x02F0, #f & 0xFF); mem:write_u8(0x02F1, #f >> 8)
  mem:write_u8(0x02F2, 0)
  mem:write_u8(0x02F7, 1)   -- go: the resident loop at $0301 picks it up
  armed = true
end
emu.register_frame_done(function()
  frame_no = frame_no + 1
  if cur == 0 and frame_no == 120 then
    for i, b in ipairs(prog) do mem:write_u8(0x02FF + i, b) end
    mem:write_u8(0x02F7, 0)
    log(string.format("routine planted at $0300 (%d bytes), %d steps", #prog, #steps))
    cur = 1; arm(cur)
    cpu.state["PC"].value = 0x0300  -- the only PC write; later steps use the go flag
  elseif armed and mem:read_u8(0x02F2) == 0xA5 then
    armed = false
    local n = (mem:read_u8(0x02F4) | mem:read_u8(0x02F5) << 8) - 0x2000
    local rx = {}
    for i = 0, n - 1 do rx[#rx + 1] = mem:read_u8(0x2000 + i) end
    local ok, desc = false, "no frame"
    if n >= 10 and rx[1] == 0x57 and rx[2] == 0x50 then
      local len = rx[7] | rx[8] << 8
      local p = {}
      for i = 9, 8 + len do p[#p + 1] = rx[i] end
      local hdr = {}
      for i = 1, 8 + len do hdr[i] = rx[i] end
      local c = crc16(hdr)
      local crcok = n == 10 + len and rx[9 + len] == (c & 0xFF) and rx[10 + len] == (c >> 8)
      ok = crcok and steps[cur].chk(rx[4], rx[5], rx[6], p)
      desc = string.format("type=%02X seq=%02X st=%02X len=%d rxcnt0=%d status=%02X crc=%s",
        rx[4], rx[5], rx[6], len, mem:read_u8(0x02F3), mem:read_u8(0x02F6), crcok and "ok" or "BAD")
      if cur == crc_step and len >= 4 then
        desc = desc .. string.format(" guest[$2008]=%02X %02X %02X %02X crc32=0x%08X",
          rx[9], rx[10], rx[11], rx[12], rx[9] | rx[10] << 8 | rx[11] << 16 | rx[12] << 24)
      end
    end
    if not ok then fails = fails + 1 end
    log(string.format("%-4s %-18s %s", ok and "ok" or "FAIL", steps[cur].name, desc))
    cur = cur + 1
    if cur > #steps then
      log(string.format("tap_faults=%d", hil.faults()))
      if hil.faults() ~= 0 then fails = fails + 1 end
      log(fails == 0 and "PASS" or string.format("FAIL %d", fails))
      out:close()
      manager.machine:exit()
    else
      arm(cur)
    end
  elseif frame_no > 6000 then
    log(string.format("FAIL timeout at step %d", cur))
    out:close()
    manager.machine:exit()
  end
end)
