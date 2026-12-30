-- wpuhil-smoke.lua — P0 capability probe for the HIL tap (A2-2008).
-- Loads wpuhil.lua, waits for the //e to reach its idle prompt, plants a
-- 65C02 probe at $0300 and jumps to it. The probe exercises:
--   (a) read-tap override: LDA $C0E0/$C0E1 must see 'W','P' from the bridge
--   (b) write tap: STA/LDA $C0EF scratch round trip ($5A)
--   (c) a real PING frame pushed through TX, the reply popped through RX
--   (d) dummy-read audit: LDA $C0E7,X with a page-neutral index (one tap)
-- Results land in $0380-$039F; this script prints them and exits.
local hil = dofile("emulator/mame/wpuhil.lua")
assert(hil, "A2_WPUHIL_DIR not set")
local cpu = manager.machine.devices[":maincpu"]
local mem = cpu.spaces["program"]

-- PING frame: 'W' 'P' 01 01 seq=33 00 00 00 crc16-lo crc16-hi (filled below)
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
local ping = {0x57, 0x50, 0x01, 0x01, 0x33, 0x00, 0x00, 0x00}
local c = crc16(ping)
ping[9], ping[10] = c & 0xFF, c >> 8

local prog = {
  0x78,                   -- SEI
  0xAD, 0xE0, 0xC0,       -- LDA $C0E0
  0x8D, 0x80, 0x03,       -- STA $0380
  0xAD, 0xE1, 0xC0,       -- LDA $C0E1
  0x8D, 0x81, 0x03,       -- STA $0381
  0xA9, 0x5A,             -- LDA #$5A
  0x8D, 0xEF, 0xC0,       -- STA $C0EF
  0xAD, 0xEF, 0xC0,       -- LDA $C0EF
  0x8D, 0x82, 0x03,       -- STA $0382
  0xA2, 0x00,             -- LDX #0
  -- txloop ($031A):
  0xBD, 0x60, 0x03,       -- LDA $0360,X
  0x8D, 0xE6, 0xC0,       -- STA $C0E6
  0xE8,                   -- INX
  0xE0, 0x0A,             -- CPX #10
  0xD0, 0xF5,             -- BNE txloop
  0xAD, 0xE8, 0xC0,       -- LDA $C0E8   (RXCNT after lockstep)
  0x8D, 0x83, 0x03,       -- STA $0383
  0xA2, 0x00,             -- LDX #0
  -- rxloop ($032D):
  0xAD, 0xE7, 0xC0,       -- LDA $C0E7
  0x9D, 0x90, 0x03,       -- STA $0390,X
  0xE8,                   -- INX
  0xE0, 0x0A,             -- CPX #10
  0xD0, 0xF5,             -- BNE rxloop
  0xA2, 0x00,             -- LDX #0
  0xBD, 0xE8, 0xC0,       -- LDA $C0E8,X (indexed, no page cross: RXCNT=0)
  0x8D, 0x84, 0x03,       -- STA $0384
  0xA9, 0xA5,             -- LDA #$A5
  0x8D, 0x8F, 0x03,       -- STA $038F  (done marker)
  0x4C, 0x45, 0x03,       -- JMP * ($0345)
}
local DONE_PC = 0x0345

local frame, planted, finished = 0, false, false
local taps_at_plant = 0
emu.register_frame_done(function()
  frame = frame + 1
  if not planted and frame == 120 then
    for i, b in ipairs(prog) do mem:write_u8(0x02FF + i, b) end
    for i, b in ipairs(ping) do mem:write_u8(0x035F + i, b) end
    mem:write_u8(0x038F, 0)
    cpu.state["PC"].value = 0x0300
    planted = true
    print(string.format("wpuhil-smoke: probe planted (%d bytes), jmp_end=$%04X", #prog, 0x02FF + #prog - 2))
  elseif planted and not finished and mem:read_u8(0x038F) == 0xA5 then
    finished = true
    local id0, id1, scr = mem:read_u8(0x0380), mem:read_u8(0x0381), mem:read_u8(0x0382)
    local rxcnt, after = mem:read_u8(0x0383), mem:read_u8(0x0384)
    local rx = {}
    for i = 0, 9 do rx[#rx + 1] = string.format("%02X", mem:read_u8(0x0390 + i)) end
    print(string.format("wpuhil-smoke: ID=%02X%02X SCRATCH=%02X RXCNT=%d RXCNT_after_indexed=%d RX=%s faults=%d",
      id0, id1, scr, rxcnt, after, table.concat(rx, " "), hil.faults()))
    local ok = id0 == 0x57 and id1 == 0x50 and scr == 0x5A and rxcnt == 10 and after == 0
      and mem:read_u8(0x0390 + 3) == 0x81 and mem:read_u8(0x0390 + 4) == 0x33 and hil.faults() == 0
    print("wpuhil-smoke: " .. (ok and "PASS" or "FAIL"))
    manager.machine:exit()
  elseif frame > 900 then
    print("wpuhil-smoke: FAIL timeout")
    manager.machine:exit()
  end
end)
