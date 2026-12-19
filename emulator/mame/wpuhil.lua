-- wpuhil.lua — MAME side of the RP2350 HIL bridge (A2-2008, plan
-- docs/architecture/mame-rp2350-hil-bridge.md §3.2).
--
-- Installs a read tap and a write tap on the slot window $C080+slot*16
-- (default slot 6: $C0E0-$C0EF). Every 65C02 access is sent synchronously
-- to cmd/a2wpuhil over the FIFO pair <dir>/req.fifo (written here) and
-- <dir>/rsp.fifo (read here) as a 4-byte {op, off, val, seq} request.
-- The emulated CPU is stopped inside the access until the bridge answers,
-- so emulated time does not advance and -nothrottle cannot race the device.
-- MAME's Lua has no socket API; plain io.open on named pipes needs none.
--
-- Use: dofile("emulator/mame/wpuhil.lua") with A2_WPUHIL_DIR set (and
-- optionally A2_WPUHIL_SLOT=1..7). Without A2_WPUHIL_DIR it does nothing.
-- Returns a table {rpc=fn, base=addr} (nil when disabled).

local dir = os.getenv("A2_WPUHIL_DIR")
if not dir or dir == "" then return nil end
local slot = tonumber(os.getenv("A2_WPUHIL_SLOT") or "6")
assert(slot >= 1 and slot <= 7, "wpuhil: slot must be 1..7")
local base = 0xC080 + slot * 16

-- Open order matches ServeFifos: the bridge opens req for reading first.
local req = assert(io.open(dir .. "/req.fifo", "wb"))
req:setvbuf("no")
local rsp = assert(io.open(dir .. "/rsp.fifo", "rb"))

local seq = 0
local faults = 0
local function rpc(op, off, val)
  seq = (seq + 1) & 0xFF
  req:write(string.char(op, off & 0x0F, val & 0xFF, seq))
  local r = rsp:read(4)
  if not r or #r < 4 then
    error("wpuhil: bridge closed the response pipe")
  end
  local st, v, s = r:byte(1, 3)
  if st ~= 0 or s ~= seq then
    faults = faults + 1
    print(string.format("wpuhil: rpc fault op=%c off=%X st=%d seq=%d/%d", op, off, st, s, seq))
    return 0xFF
  end
  return v
end

local hello = rpc(0x48, 0, 1)
assert(hello == 1, "wpuhil: bridge protocol mismatch")

local mem = manager.machine.devices[":maincpu"].spaces["program"]
-- Globals: a collected tap handle removes itself (see harness.lua).
A2_WPUHIL_RTAP = mem:install_read_tap(base, base + 15, "a2wpuhil_r",
  function(offset, data, mask)
    return rpc(0x52, offset - base, 0)
  end)
A2_WPUHIL_WTAP = mem:install_write_tap(base, base + 15, "a2wpuhil_w",
  function(offset, data, mask)
    rpc(0x57, offset - base, data)
  end)
print(string.format("wpuhil: slot %d window $%04X-$%04X bridged via %s", slot, base, base + 15, dir))
return {rpc = rpc, base = base, faults = function() return faults end}
