-- apple2-lab headless MAME harness (MAME 0.285 Lua API).
--
-- Configured entirely by environment variables so the Go/shell driver can
-- stay generic:
--   A2_OUT          output directory (required)
--   A2_FRAMES       frames to run before the first capture (default 300)
--   A2_KEYS         text to type after A2_KEY_DELAY frames ("\n" = Return)
--   A2_KEY_DELAY    frame at which to start typing (default 120)
--   A2_POST_FRAMES  frames to run after typing finishes (default 300)
--   A2_MAILBOX      hex address of the test mailbox (default 0300)
--   A2_MEMDUMPS     comma list of start:len hex ranges to dump (e.g. 0300:100)
--   A2_LIVE         "1": never exit on A2_FRAMES; instead poll A2_OUT/ctl/ every
--                   15 frames: "snap" -> capture (result.json, snap.png) then
--                   write ctl/snap.done; "exit" -> quit MAME.
--   A2_SSC_IRQ      "on": emu-run.sh sets the Super Serial Card's Interrupts
--                   jumper via a MAME cfg file; the harness verifies it.
--   A2_CAPS         "off": release the IIe Caps Lock (a TOGGLE field that
--                   MAME powers up engaged) with a simulated key press
--   A2_MARK         hex address of the timing-mark byte (default 037C). Every
--                   non-zero write is timestamped with emulated time, giving
--                   exact per-region timings without on-target timers.
--
-- Outputs in A2_OUT:
--   result.json   frame counts, mailbox bytes, 40-col text lines, soft switches
--   screen.txt    40-column text page 1 as plain text
--   mem_<start>.bin  raw memory dumps
--   snap.png      screen snapshot (MAME core renderer)
--
-- The harness only READS memory through the CPU address space. Reads of
-- $C0xx status switches are side-effect free on the IIe; nothing here
-- touches switches that change state.

local out = os.getenv("A2_OUT") or error("A2_OUT not set")
local frames = tonumber(os.getenv("A2_FRAMES") or "300")
local keys = os.getenv("A2_KEYS")
if keys == "" then keys = nil end
local key_delay = tonumber(os.getenv("A2_KEY_DELAY") or "120")
local post = tonumber(os.getenv("A2_POST_FRAMES") or "300")
local mailbox = tonumber(os.getenv("A2_MAILBOX") or "0300", 16)
local memdumps = os.getenv("A2_MEMDUMPS") or ""
local mark_addr = tonumber(os.getenv("A2_MARK") or "037C", 16)
-- The Lua API exposes no device clock; MAME 0.285 `-listxml apple2ee`
-- reports maincpu clock="1021800" (the IIe's average rate, including the
-- stretched 65th cycle of each scanline).
local live = os.getenv("A2_LIVE") == "1"
-- A2_SSC_IRQ=on is applied by emu-run.sh as a MAME cfg file (the card
-- latches the jumper at reset); here we only verify it took effect.
if os.getenv("A2_SSC_IRQ") == "on" then
  local port = manager.machine.ioport.ports[":sl2:ssc:DSWX"]
  if not port then error("A2_SSC_IRQ=on but no SSC in slot 2") end
  if (port:read() & 4) ~= 0 then error("A2_SSC_IRQ=on but the SSC Interrupts jumper is still Off") end
end
local caps = os.getenv("A2_CAPS") or ""
local caps_field = nil
if caps == "off" then
  local port = manager.machine.ioport.ports[":keyb_special"]
  caps_field = port and port.fields["Caps Lock"]
end
local cpu_clock = tonumber(os.getenv("A2_CPU_CLOCK") or "1021800")

local machine = manager.machine
local cpu = machine.devices[":maincpu"]
local mem = cpu.spaces["program"]
local frame = 0
local marks = {}

-- Must be global: a collected tap/subscription handle removes itself.
A2_MARK_TAP = mem:install_write_tap(mark_addr, mark_addr, "a2lab_marks",
  function(offset, data, mask)
    local v = data & 0xff
    if v ~= 0 then
      marks[#marks + 1] = string.format("[%d,%.9f]", v, machine.time:as_double())
    end
  end)
local typed_at = nil
local done = false

local function json_str(s)
  return '"' .. s:gsub('\\', '\\\\'):gsub('"', '\\"'):gsub('%c', function(c)
    return string.format('\\u%04x', c:byte()) end) .. '"'
end

-- Apple II text row base addresses (page 1).
local function row_addr(r)
  return 0x400 + 0x80 * (r % 8) + 0x28 * (r // 8)
end

local function screen_char(b)
  local c = b & 0x7f
  if c < 0x20 then c = c + 0x40 end -- inverse/flash uppercase range
  return string.char(c)
end

local complete = false

local function capture()
  local lines = {}
  for r = 0, 23 do
    local t = {}
    local base = row_addr(r)
    for c = 0, 39 do t[#t + 1] = screen_char(mem:read_u8(base + c)) end
    lines[#lines + 1] = table.concat(t)
  end
  local f = io.open(out .. "/screen.txt", "w")
  f:write(table.concat(lines, "\n"), "\n")
  f:close()

  local mb = {}
  for i = 0, 127 do mb[#mb + 1] = string.format("%02x", mem:read_u8(mailbox + i)) end

  for spec in memdumps:gmatch("[^,]+") do
    local s, l = spec:match("(%x+):(%x+)")
    s, l = tonumber(s, 16), tonumber(l, 16)
    local fh = io.open(string.format("%s/mem_%04x.bin", out, s), "wb")
    for a = s, s + l - 1 do fh:write(string.char(mem:read_u8(a))) end
    fh:close()
  end

  -- Status soft switches (bit 7): read-only, no side effects on the IIe.
  local sw = {}
  local names = { [0x18] = "80store", [0x1a] = "text", [0x1c] = "page2",
                  [0x1d] = "hires", [0x1f] = "80col" }
  for a, n in pairs(names) do
    sw[#sw + 1] = string.format('"%s":%s', n, (mem:read_u8(0xc000 + a) & 0x80) ~= 0 and "true" or "false")
  end

  local capsv = "null"
  local kp = manager.machine.ioport.ports[":keyb_special"]
  if kp then capsv = ((kp:read() & 1) ~= 0) and "true" or "false" end
  sw[#sw + 1] = '"capslock":' .. capsv

  local jl = {}
  for _, l in ipairs(lines) do jl[#jl + 1] = json_str(l) end
  local f2 = io.open(out .. "/result.json", "w")
  f2:write(string.format(
    '{"complete":%s,"frames":%d,"emu_time":%.6f,"cpu_clock":%d,"pc":%d,"mailbox_addr":%d,"mailbox":"%s","marks":[%s],"switches":{%s},"text40":[%s]}\n',
    complete and "true" or "false", frame, machine.time:as_double(), cpu_clock, cpu.state["PC"].value, mailbox,
    table.concat(mb), table.concat(marks, ","), table.concat(sw, ","), table.concat(jl, ",")))
  f2:close()

  machine.video:snapshot()
end

-- Must be a global: a collected subscription object unsubscribes itself.
A2_FRAME_SUB = emu.add_machine_frame_notifier(function()
  if done then return end
  frame = frame + 1
  if caps_field then
    -- Toggle fields flip on a press transition: press on frame 3, release on 6.
    if frame == 3 then caps_field:set_value(1) end
    if frame == 6 then caps_field:clear_value() end
  end
  if keys and frame == key_delay then
    machine.natkeyboard:post(keys)
    typed_at = frame
  end
  if live then
    if frame % 15 == 0 then
      local ctl = out .. "/ctl/"
      local f = io.open(ctl .. "snap", "r")
      if f then
        f:close()
        os.remove(ctl .. "snap")
        capture()
        local d = io.open(ctl .. "snap.done", "w")
        d:write(tostring(frame))
        d:close()
      end
      f = io.open(ctl .. "exit", "r")
      if f then
        f:close()
        os.remove(ctl .. "exit")
        machine:exit()          -- the stop notifier captures (complete=false)
      end
    end
    return
  end
  local target = frames
  if keys then
    target = math.max(frames, key_delay + post)
    if machine.natkeyboard.is_posting then return end
  end
  if frame >= target then
    done = true
    complete = true
    capture()
    machine:exit()
  end
end)

-- If MAME stops for any other reason (-seconds_to_run, error, exit file in
-- live mode) before the target frame, still leave a result behind, marked
-- "complete": false, so a short time budget is visible instead of silent.
A2_STOP_SUB = emu.add_machine_stop_notifier(function()
  if not done then
    done = true
    capture()
  end
end)
