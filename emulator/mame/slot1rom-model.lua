-- slot1rom-model.lua - bounded MAME model of the gh#50 / A2-3798 Slot-1
-- executable ROM experiment (apple2ee, read taps only; no firmware flash).
--
-- Load through A2_HARNESS_EXTRA with the stock-nmos profile (no cards):
--   A2_HARNESS_EXTRA=emulator/mame/slot1rom-model.lua
--
-- Models:
--   * Slot-1 DEVSEL ID registers $C090='W', $C091='P' (presence probe;
--     the real card's fast-plane registers are not part of this model).
--   * The bounded 7-byte IOSEL template $C180-$C186:
--       A9 11 A2 22 A0 33 60  (LDA #$11 / LDX #$22 / LDY #$33 / RTS)
--     Other addresses in the slot ROM page are left to the machine (the
--     stock empty slot returns floating bus).
-- The probe at $0300 verifies the ID gate, JSR $C180 returns A/X/Y and
-- RTS returns control, and prints PASS/FAIL.  Cycles are measured in the
-- host 65C02 simulator test, not here.

local cpu = manager.machine.devices[":maincpu"]
local mem = cpu.spaces["program"]

local template = {0xA9, 0x11, 0xA2, 0x22, 0xA0, 0x33, 0x60}
local reads = 0

-- Keep tap handles globally: a collected tap handle removes itself.
A2_SLOT1ROM_ID_TAP = mem:install_read_tap(0xC090, 0xC091, "slot1rom_id",
  function(offset, data, mask)
    if offset == 0xC090 then return 0x57 end
    return 0x50
  end)

A2_SLOT1ROM_ROM_TAP = mem:install_read_tap(0xC180, 0xC186, "slot1rom_exec",
  function(offset, data, mask)
    reads = reads + 1
    return template[offset - 0xC180 + 1]
  end)

-- Probe at $0300:
--   canonicalize //e softswitches (80STORE off, RAMRD/RAMWRT main,
--   INTCXROM off) so the model and stores are in main RAM / slot ROM
--   LDA $C090; STA $0380        ; ID0 'W'
--   LDA $C091; STA $0381        ; ID1 'P'
--   LDA $C015; STA $0385        ; INTCXROM status (expect $00)
--   JSR $C180                   ; bounded executable template
--   STA $0382; STX $0383; STY $0384
--   LDA #$A5; STA $038F         ; done marker
--   JMP $032F (self)
local prog = {
  0x8D, 0x00, 0xC0, 0x8D, 0x02, 0xC0, 0x8D, 0x04, 0xC0,
  0x8D, 0x06, 0xC0,
  0xAD, 0x90, 0xC0, 0x8D, 0x80, 0x03,
  0xAD, 0x91, 0xC0, 0x8D, 0x81, 0x03,
  0xAD, 0x15, 0xC0, 0x8D, 0x85, 0x03,
  0x20, 0x80, 0xC1,
  0x8D, 0x82, 0x03, 0x8E, 0x83, 0x03, 0x8C, 0x84, 0x03,
  0xA9, 0xA5, 0x8D, 0x8F, 0x03,
  0x4C, 0x2F, 0x03,
}

local frame, planted, finished = 0, false, false
emu.register_frame_done(function()
  frame = frame + 1
  if not planted and frame == 240 then
    for i, b in ipairs(prog) do mem:write_u8(0x02FF + i, b) end
    mem:write_u8(0x038F, 0)
    cpu.state["PC"].value = 0x0300
    planted = true
    print(string.format("slot1rom-model: probe planted (%d bytes) at $0300",
                        #prog))
  elseif planted and not finished and mem:read_u8(0x038F) == 0xA5 then
    finished = true
    local id0 = mem:read_u8(0x0380)
    local id1 = mem:read_u8(0x0381)
    local a = mem:read_u8(0x0382)
    local x = mem:read_u8(0x0383)
    local y = mem:read_u8(0x0384)
    local status = mem:read_u8(0x0385)
    local ok = id0 == 0x57 and id1 == 0x50 and
               a == 0x11 and x == 0x22 and y == 0x33 and
               status == 0x00 and reads == #template
    print(string.format(
      "slot1rom-model: ID=%02X%02X A=%02X X=%02X Y=%02X status=%02X reads=%d",
      id0, id1, a, x, y, status, reads))
    print("slot1rom-model: " .. (ok and "PASS" or "FAIL"))
    manager.machine:exit()
  elseif frame > 480 then
    print(string.format("slot1rom-model: FAIL timeout planted=%s marker=%02X reads=%d",
                        tostring(planted), mem:read_u8(0x038F), reads))
    manager.machine:exit()
  end
end)
