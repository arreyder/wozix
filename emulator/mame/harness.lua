-- apple2-lab headless MAME harness (MAME 0.285 Lua API).
--
-- Configured entirely by environment variables so the Go/shell driver can
-- stay generic:
--   A2_OUT          output directory (required)
--   A2_FRAMES       frames to run before the first capture (default 300)
--   A2_KEYS         text to type after A2_KEY_DELAY frames ("\n" = Return); "{w:N}" = wait N frames after the previous chunk finished typing
--   A2_KEY_DELAY    frame at which to start typing (default 120)
--   A2_POST_FRAMES  frames to run after typing finishes (default 300)
--   A2_MAILBOX      hex address of the test mailbox (default 0300)
--   A2_MEMDUMPS     comma list of start:len hex ranges to dump (e.g. 0300:100)
--   A2_LIVE         "1": never exit on A2_FRAMES; instead poll A2_OUT/ctl/ every
--                   15 frames: "snap" -> capture (result.json, snap.png) then
--                   write ctl/snap.done; "exit" -> quit MAME.
--   A2_PROFILE      path of a MAME debugger trace to write (requires emu-run
--                   to pass -debug -debugger none, which it does when this is
--                   set). Line format, one per executed instruction:
--                     CYCLES|OP|A|X|Y|SP|P PC: disassembly
--                   CYCLES is MAME's totalcycles before the instruction.
--                   Watchpoint events in the same stream, in order:
--                     @R CYCLES ADDR DATA / @W CYCLES ADDR DATA
--   A2_PROFILE_START "boot" (default); "mark" = "mark:1"; "mark:N": start at
--                   the first write of N (decimal) to the timing-mark byte
--                   (A2_MARK, default $037C). Kernel k writes 2k+1 / 2k+2.
--                   "entry:ADDR:HEXBYTES": start when execution reaches ADDR
--                   while memory there holds HEXBYTES (the program's first
--                   bytes; the ProDOS loader also runs at $2000)
--   A2_PROFILE_STOP  "done" (default): stop when the mailbox state ($0304)
--                   becomes 2; "end": stop when the run ends; "mark:N"
--   A2_PROFILE_MEM  "io" (default): watch $C000-$C0FF; "zp": also $0000-$01FF;
--                   "all": also $0000-$BFFF (slow, large traces)
--   A2_BANKDUMPS    comma list of bank:start:len hex ranges of aux RAM
--                   ($0200-$BFFF), written to bank<BB>_<SSSS>.bin when the
--                   run ends. It moves the memory softswitches, so it never
--                   runs for a live snapshot.
--   A2_SSC_IRQ      "on": emu-run.sh sets the Super Serial Card's Interrupts
--                   jumper via a MAME cfg file; the harness verifies it.
--   A2_RW_BANKS     N: mask RamWorks bank numbers to N banks (test model)
--   A2_NMOS_MONITOR raw file staged at $6000 for NMOS foreground tests
--   A2_SSC_FOLLOW_BAUD N: retune slot N's null modem to the rate written
--                   to the 6551 control register (baud negotiation tests);
--                   result.json "baud_changes" lists [rate, emu_time]
--   A2_SSC_FLOW     "N:rts": slot N's null modem honours the 6551 RTS line
--   A2_DEBUG_SSC    "1": print slot 3 6551 command writes and status reads
--                   showing OVRN (emulated cycle, PC) to the MAME log;
--                   "2": print every received byte the program reads;
--                   "3": both (A2-946: with the SSC Interrupts jumper off
--                   the guest's own overrun counter never moves, so the
--                   MAME-side OVRN line is the only overrun witness)
--   A2_CAPS         "off": release the IIe Caps Lock (a TOGGLE field that
--                   MAME powers up engaged) with a simulated key press
--   A2_MARK         hex address of the timing-mark byte (default 037C). Every
--                   non-zero write is timestamped with emulated time, giving
--                   exact per-region timings without on-target timers.
--   A2_HARNESS_EXTRA path of one more Lua script loaded at startup, next to
--                   the harness (e.g. emulator/mame/wpuhil.lua for a slot-6
--                   WPU HIL run).  Unset or empty: nothing changes.
--
-- Outputs in A2_OUT:
--   result.json   frame counts, mailbox bytes, 40-col text lines, soft switches
--   screen.txt    40-column text page 1 as plain text
--   mem_<start>.bin  raw memory dumps
--   snap.png      screen snapshot (MAME core renderer)
--
-- Normal captures only read memory and status switches. The opt-in NMOS
-- fixture stages the same raw RAM image as the physical Applesoft uploader.

local out = os.getenv("A2_OUT") or error("A2_OUT not set")
local frames = tonumber(os.getenv("A2_FRAMES") or "300")
local keys = os.getenv("A2_KEYS")
if keys == "" then keys = nil end
-- "{w:N}" inside A2_KEYS: type the next chunk N frames after the previous
-- chunk has finished typing (lets a program finish before more input).
local chunks = {}
if keys then
  local wait, pos = 0, 1
  for pre, n, nxt in keys:gmatch("()%{w:(%d+)%}()") do
    chunks[#chunks + 1] = { text = keys:sub(pos, pre - 1), wait = wait }
    wait, pos = tonumber(n), nxt
  end
  chunks[#chunks + 1] = { text = keys:sub(pos), wait = wait }
end
local chunk_i, idle_since = 0, nil
local key_delay = tonumber(os.getenv("A2_KEY_DELAY") or "120")
local post = tonumber(os.getenv("A2_POST_FRAMES") or "300")
local mailbox = tonumber(os.getenv("A2_MAILBOX") or "0300", 16)
local memdumps = os.getenv("A2_MEMDUMPS") or ""
local bankdumps = os.getenv("A2_BANKDUMPS") or ""
local mark_addr = tonumber(os.getenv("A2_MARK") or "037C", 16)
-- The Lua API exposes no device clock; MAME 0.285 `-listxml apple2ee`
-- reports maincpu clock="1021800" (the IIe's average rate, including the
-- stretched 65th cycle of each scanline).
local live = os.getenv("A2_LIVE") == "1"
-- A2_SSC_IRQ=on is applied by emu-run.sh as a MAME cfg file (the card
-- latches the jumper at reset); here we only verify it took effect.
-- A2-946: always report the card's Interrupts jumper (SW2-6).  value 0 is
-- the "Interrupts On" position (the cfg A2_SSC_IRQ=on writes); anything with
-- bit 2 set is Off.  The old code only looked when A2_SSC_IRQ=on, so a run
-- could not say which posture it actually booted.
do
  local port = manager.machine.ioport.ports[":sl2:ssc:DSWX"]
  if port then
    local v = port:read()
    print(string.format("a2lab: SSC Interrupts DSWX=%d, IRQ forwarding %s",
                        v, (v & 4) == 0 and "ON" or "OFF"))
    if os.getenv("A2_SSC_IRQ") == "on" and (v & 4) ~= 0 then
      error("A2_SSC_IRQ=on but the SSC Interrupts jumper is still Off")
    end
  elseif os.getenv("A2_SSC_IRQ") == "on" then
    error("A2_SSC_IRQ=on but no SSC in slot 2")
  end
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

-- A2-2093: an opt-in extra autoboot script, so a run can add machine taps
-- (the WPU HIL slot tap) without a second harness.  Loaded once, right here,
-- before any frame callback can fire.
local extra_script = os.getenv("A2_HARNESS_EXTRA")
if extra_script and extra_script ~= "" then dofile(extra_script) end
local mem = cpu.spaces["program"]
local function stage_nmos(path, address, limit)
  assert(machine.system.name == "apple2e", "NMOS fixture requires the apple2e driver")
  local f = assert(io.open(path, "rb"))
  local image = f:read("a")
  f:close()
  assert(limit and limit <= 0x3E00 and #image > 0 and #image <= limit and
    address >= 0x0800 and address + #image <= 0xc000,
    string.format("NMOS image size $%X is outside its allowed RAM range at $%X", #image, address))
  for i = 1, #image do mem:write_u8(address - 1 + i, image:byte(i)) end
end
local nmos_image = os.getenv("A2_NMOS_MONITOR")
if nmos_image then
  stage_nmos(nmos_image, tonumber(os.getenv("A2_NMOS_ADDRESS") or "6000", 16),
    tonumber(os.getenv("A2_NMOS_MAX") or "2400", 16))
end
local nmos_fixture = os.getenv("A2_NMOS_FIXTURE")
if nmos_fixture then stage_nmos(nmos_fixture, 0x1000, 0x2000) end
local frame = 0
local marks = {}

-- ---------------------------------------------------------------- keyboard
-- A2-923: the //e's own keys.  natkeyboard types characters; the arrows,
-- DELETE and the modifiers are ioport fields.  A2_KEY_MODE=fields types
-- everything through the fields instead -- one press, one guest keystroke,
-- whatever the press length (no-disk probes: A held 8 frames, B 2, C 1 ->
-- "]ABC"; and the suite's characters, shifted ones included, echo exactly).
-- A2-923's own first attempt at this block had `{ assert(f, msg) }` in a
-- table constructor: assert() returns ALL its arguments, so the error
-- message string became a second "field", set_value() threw inside the
-- frame notifier every frame, and every field the block touched stayed
-- pressed -- which the guest read as a flood of the last typed character.
-- Keep the field alone in the table.
--
-- A2_KEYS may carry {k:NAME} tokens: up/down/left/right/delete/return/esc,
-- ctrl-a..ctrl-z, opt-a..opt-z.  opt- is Solid Apple: on this keyboard
-- Control+^H/^U/^J/^K IS the arrow wire ($88/$95/$8A/$8B) and the kernel
-- folds it to a CSI, while Solid Apple takes the non-CSI path and the
-- reader gets the control code (docs/CONSOLE.md sec 4b -- "a real ^U is
-- typed OPTION+U").  In fields mode every character is one field press:
-- shifted characters hold Left Shift (the field names are "c  C", "4  $").
local key_actions = {}
local key_act = nil
local key_ports = { ":X0", ":X1", ":X2", ":X3", ":X4", ":X5", ":X6", ":X7" }
local function key_field(tag, name)
  local p = manager.machine.ioport.ports[tag]
  return p and p.fields[name] or nil
end
local key_fields = {
  up = key_field(":X6", "\226\134\145"),        -- U+2191
  down = key_field(":X7", "\226\134\147"),      -- U+2193
  left = key_field(":X7", "\226\134\144"),      -- U+2190
  right = key_field(":X7", "\226\134\146"),     -- U+2192
  delete = key_field(":X7", "Delete"),
  ["return"] = key_field(":X6", "Return"),
  esc = key_field(":X0", "Esc"),
}
local key_special = manager.machine.ioport.ports[":keyb_special"]
local key_mod = {
  ctrl = key_special and key_special.fields["Control"] or nil,
  opt = key_special and key_special.fields["Solid Apple"] or nil,
  shift = key_special and key_special.fields["Left Shift"] or nil,
}
local key_hold = {
  shift = key_mod.shift,
  open = key_special and key_special.fields["Open Apple"] or nil,
  closed = key_mod.opt,
}
-- A2-2013: A2_SHIFT_MOD=on|off sets the //e "Shift key mod" config field
-- (PB2 wired to Shift) when the driver has one; every config field whose
-- name mentions shift is logged to OUT/modlog.txt either way.
do
  local want = os.getenv("A2_SHIFT_MOD")
  local fh = io.open(out .. "/modlog.txt", "a")
  for tag, p in pairs(manager.machine.ioport.ports) do
    for name, f in pairs(p.fields) do
      if name:lower():find("shift") then
        local okb, before = pcall(function() return f.user_value end)
        local oks, err = true, nil
        if want and name:lower():find("mod") then
          oks, err = pcall(function() f.user_value = (want == "on") and f.mask or 0 end)
        end
        local oka, after = pcall(function() return f.user_value end)
        if fh then
          fh:write(string.format("cfg %s %q mask=%02X user_value %s -> %s set_ok=%s %s\n", tag, name,
            f.mask, tostring(okb and before), tostring(oka and after), tostring(oks), tostring(err or "")))
        end
      end
    end
  end
  if fh then fh:close() end
end
local function mod_probe(tag)
  local sp = manager.machine.devices[":maincpu"].spaces["program"]
  local fh = io.open(out .. "/modlog.txt", "a")
  if fh then
    fh:write(string.format("%d %s C061=%02X C062=%02X C063=%02X\n", frame, tag,
      sp:read_u8(0xc061), sp:read_u8(0xc062), sp:read_u8(0xc063)))
    fh:close()
  end
end
local function key_letter(ch)
  local want = ch .. "  " .. string.upper(ch)
  for _, tag in ipairs(key_ports) do
    local f = key_field(tag, want)
    if f then return f end
  end
  return nil
end
-- every character the keyboard can send, from the field names: "c  C" is
-- the c key (unshifted c, shifted C), "4  $" is 4/$, and so on
local key_chars = {}
for _, tag in ipairs(key_ports) do
  local p = manager.machine.ioport.ports[tag]
  if p then
    for name, f in pairs(p.fields) do
      local lo, hi = name:match("^(.)  (.)$")
      if lo then
        key_chars[lo] = { field = f, shift = false }
        key_chars[hi] = { field = f, shift = true }
      end
    end
  end
end
for ch, name in pairs({ [" "] = "Space", ["\r"] = "Return", ["\n"] = "Return",
                        ["\t"] = "Tab", ["\27"] = "Esc" }) do
  for _, tag in ipairs(key_ports) do
    local f = key_field(tag, name)
    if f then key_chars[ch] = { field = f, shift = false } break end
  end
end
-- one key action is a list of steps: set fields to value, then wait `wait`
-- frames.  A plain key: press, 8, release, 4.  A shifted character or a
-- modified key: modifier down, 4, key down, 8, key up, 4, modifier up, 4.
local function build_steps(text)
  local steps = {}
  local function add(wait, fields, value)
    if fields and fields[1] then
      steps[#steps + 1] = { wait = wait, fields = fields, value = value }
    end
  end
  local function add_key(fields)
    add(4, fields, 1); add(8, fields, 0)
  end
  local function add_mod(mod, key)
    add(4, { mod }, 1); add(4, { key }, 1); add(8, { key }, 0); add(4, { mod }, 0)
  end
  local i = 1
  while i <= #text do
    -- A2-2013: {h:MOD:N} holds a lone modifier (shift/open/closed) for N
    -- frames, no other key; the PB bytes $C061-$C063 are logged mid-hold
    -- and after release to OUT/modlog.txt.
    local hm, hn = text:match("^%{h:(%a+):(%d+)%}", i)
    if hm then
      local hf = key_hold[hm]
      assert(hf, "A2_KEYS: no hold field for {h:" .. hm .. "}")
      steps[#steps + 1] = { wait = tonumber(hn) // 2, fields = { hf }, value = 1 }
      steps[#steps + 1] = { wait = tonumber(hn) - tonumber(hn) // 2, fields = {}, value = 0, probe = hm .. ":held" }
      steps[#steps + 1] = { wait = 4, fields = { hf }, value = 0 }
      steps[#steps + 1] = { wait = 4, fields = {}, value = 0, probe = hm .. ":released" }
      i = i + #hm + #hn + 5
      goto continue
    end
    local token = text:match("^%{k:([%a%-]+)%}", i)
    if token then
      if key_fields[token] then
        -- assert() returns ALL its arguments: keep the field alone in the
        -- table or the message string would be pressed too
        local f = assert(key_fields[token], "A2_KEYS: no field for {" .. token .. "}")
        add_key({ f })
      else
        local mod, ch = token:match("^(%a+)-(%a)$")
        local m = mod and key_mod[mod]
        local f = ch and key_letter(ch)
        assert(m and f, "A2_KEYS: no field for {" .. token .. "}")
        add_mod(m, f)
      end
      i = i + #token + 4
    else
      local b = text:byte(i)
      local ch = text:sub(i, i)
      local cf = (b >= 1 and b <= 26 and b ~= 9 and b ~= 10 and b ~= 13)
        and key_letter(string.char(96 + b)) or nil
      if cf and key_mod.ctrl then
        add_mod(key_mod.ctrl, cf)
      else
        local m = key_chars[ch]
        assert(m and m.field, "A2_KEYS: no key field for " .. string.format("%q", ch))
        if m.shift and key_mod.shift then
          add(4, { key_mod.shift }, 1); add(8, { m.field }, 1)
          add(4, { m.field }, 0); add(4, { key_mod.shift }, 0)
        else
          add(8, { m.field }, 1); add(4, { m.field }, 0)
        end
      end
      i = i + 1
    end
    ::continue::
  end
  return steps
end
-- default mode: natkeyboard posts plain runs (A2-889/A2-891 semantics),
-- control bytes through Control+letter, {k:...} tokens through the fields.
-- A chunk that uses field presses and a later natkeyboard post in the same
-- run do not mix (see the header), so the A2-923 suite sets
-- A2_KEY_MODE=fields.
local function post_keys(text)
  if (os.getenv("A2_KEY_MODE") or "natkeyboard") == "fields" then
    key_actions[#key_actions + 1] = { steps = build_steps(text) }
    return
  end
  local i, plain = 1, {}
  local function flush()
    if #plain > 0 then
      key_actions[#key_actions + 1] = { text = table.concat(plain) }
      plain = {}
    end
  end
  while i <= #text do
    local token = text:match("^%{k:([%a%-]+)%}", i)
    if token then
      flush()
      key_actions[#key_actions + 1] = { steps = build_steps(text:sub(i, i + #token + 3)) }
      i = i + #token + 4
    else
      local b = text:byte(i)
      local cf = (b >= 1 and b <= 26) and key_letter(string.char(96 + b)) or nil
      if cf and key_mod.ctrl and b < 32 and b ~= 9 and b ~= 10 and b ~= 13 then
        flush()
        key_actions[#key_actions + 1] = { steps = build_steps(text:sub(i, i)) }
      else
        plain[#plain + 1] = text:sub(i, i)
      end
      i = i + 1
    end
  end
  flush()
end
-- A2-923 debug aid: A2_KBD_DEBUG=<path> dumps the resolved fields once.
local kbd_debug_path = os.getenv("A2_KBD_DEBUG")
if kbd_debug_path then
  local fh = assert(io.open(kbd_debug_path, "w"))
  for ch, m in pairs(key_chars) do fh:write(string.format("char %q -> %s shift=%s\n", ch, tostring(m.field), tostring(m.shift))) end
  for k, v in pairs(key_fields) do fh:write(string.format("key %s -> %s\n", k, tostring(v))) end
  for k, v in pairs(key_mod) do fh:write(string.format("mod %s -> %s\n", k, tostring(v))) end
  fh:close()
end
local function key_action_step()
  if key_act then
    if frame < key_act.at then return end
    local s = key_act.steps[key_act.i]
    for _, f in ipairs(s.fields) do f:set_value(s.value) end
    if s.probe then mod_probe(s.probe) end
    key_act.i = key_act.i + 1
    key_act.at = frame + s.wait
    if key_act.i > #key_act.steps then key_act = nil end
    return
  end
  if machine.natkeyboard.is_posting then return end
  local a = table.remove(key_actions, 1)
  if not a then return end
  if a.text then
    machine.natkeyboard:post(a.text)
  else
    key_act = { steps = a.steps, i = 1, at = frame }
  end
end

-- ---------------------------------------------------------------- profiling
local prof_path = os.getenv("A2_PROFILE")
if prof_path == "" then prof_path = nil end
local prof_start = os.getenv("A2_PROFILE_START") or "boot"
local prof_stop = os.getenv("A2_PROFILE_STOP") or "done"
local prof_mem = os.getenv("A2_PROFILE_MEM") or "io"
local prof_state = "off"            -- off -> on -> stopped
local function markval(spec)
  if spec == "mark" then return 1 end
  local n = spec:match("^mark:(%d+)$")
  return n and tonumber(n) or nil
end
local prof_start_mark = markval(prof_start)
local prof_stop_mark = markval(prof_stop)
local prof_start_frame = tonumber(prof_start:match("^frame:(%d+)$"))
local prof_stop_frame = tonumber(prof_stop:match("^frame:(%d+)$"))
local dbg = manager.machine.debugger
local timeline_spec = os.getenv("A2_TIMELINE") -- NAME:HEXADDR:HEXLEN[, ...]
local timeline, timeline_active
local timeline_all_banks = os.getenv("A2_TIMELINE_ALL_BANKS") == "1"

local rwbank = 0
-- fields: totalcycles|opcode|A|X|Y|SP|P|operand word|word at zp operand
-- (the last two let the profiler audit page-crossing timing)
local TRACE_FMT = '{tracelog "%d|%X|%X|%X|%X|%X|%X|%X|%X ",totalcycles,b@pc,a,x,y,sp,p,w@(pc+1),w@(b@(pc+1))}'
local SNAP_FMT = '@S lcbank2=%X lcram=%X ramrd=%X ramwrt=%X intcx=%X altzp=%X slotc3=%X store80=%X page2=%X hires=%X'

local function prof_watch()
  local function watch(lo, len)
    dbg:command(string.format('wpset %x,%x,r,1,{tracelog "@R %%d %%X %%X\\n",totalcycles,wpaddr,wpdata;g}', lo, len))
    dbg:command(string.format('wpset %x,%x,w,1,{tracelog "@W %%d %%X %%X\\n",totalcycles,wpaddr,wpdata;g}', lo, len))
  end
  if prof_mem ~= "none" then watch(0xc000, 0x100) end
  for lo, len in (os.getenv("A2_PROFILE_IO") or ""):gmatch("(%x+):(%x+)") do
    watch(tonumber(lo, 16), tonumber(len, 16))
  end
  if prof_mem ~= "all" then -- timing marks split the profile into windows
    dbg:command(string.format('wpset %x,1,w,1,{tracelog "@W %%d %%X %%X\\n",totalcycles,wpaddr,wpdata;g}', mark_addr))
  end
  if prof_mem == "zp" then watch(0x0000, 0x200) end
  if prof_mem == "all" then watch(0x0000, 0xc000) end
end

local function prof_need_dbg()
  if not dbg then error("A2_PROFILE set but MAME has no debugger (-debug missing)") end
end

local function prof_on(mark)
  if prof_state ~= "off" then return end
  prof_need_dbg()
  prof_state = "on"
  dbg:command('trace ' .. prof_path .. ',maincpu,noloop,' .. TRACE_FMT)
  -- Soft-switch snapshot for traces that start mid-run: the status reads
  -- $C011-$C01D have no side effects; RWBank comes from a write tap.
  local function sw(a) return (mem:read_u8(a) & 0x80) ~= 0 and 1 or 0 end
  dbg:command(string.format('tracelog "' .. SNAP_FMT .. ' rwbank=%X\\n"',
    sw(0xc011), sw(0xc012), sw(0xc013), sw(0xc014), sw(0xc015), sw(0xc016), sw(0xc017), sw(0xc018), sw(0xc01c), sw(0xc01d), rwbank))
  -- started by a mark write: that write happened before tracing, log it
  if mark then
    dbg:command(string.format('tracelog "@W %%d %X %X\\n",totalcycles', mark_addr, mark))
  end
  prof_watch()
  dbg:command('go')
end

-- "entry:ADDR:HEXBYTES": a debugger breakpoint at ADDR, conditioned on the
-- program's first bytes being in memory (the ProDOS loader also runs at
-- $2000), opens the trace before the entry instruction executes. The
-- snapshot is read by the debugger (side-effect-free status bytes); the
-- write-only RAMWorks bank comes from debugger variable temp0, which the
-- $C073 write tap keeps current.
local function prof_arm_entry(spec)
  prof_need_dbg()
  local addr, bytes = spec:match("^entry:(%x+):(%x+)$")
  if not addr then error("A2_PROFILE_START: want entry:ADDR:HEXBYTES, got " .. spec) end
  local a = tonumber(addr, 16)
  local cond = {}
  for i = 0, #bytes / 2 - 1 do
    cond[#cond + 1] = string.format("(b@%x == 0x%s)", a + i, bytes:sub(2 * i + 1, 2 * i + 2))
  end
  prof_state = "on"
  prof_watch()
  dbg:command(string.format("temp0=%x", rwbank))
  local snap = string.format('tracelog "%s rwbank=%%X\\n",%s', SNAP_FMT,
    "(b@c011>>7),(b@c012>>7),(b@c013>>7),(b@c014>>7),(b@c015>>7),(b@c016>>7),(b@c017>>7),(b@c018>>7),(b@c01c>>7),(b@c01d>>7),temp0")
  -- the breakpoint fires after the entry instruction's trace hook: log
  -- that instruction ourselves (same format, MAME's disassembly unavailable)
  local first = 'tracelog "%d|%X|%X|%X|%X|%X|%X|%X|%X %X: (entry)\\n",totalcycles,b@pc,a,x,y,sp,p,w@(pc+1),w@(b@(pc+1)),pc'
  dbg:command(string.format('bpset %x,%s,{trace %s,maincpu,noloop,%s;%s;%s;bpclear;g}',
    a, table.concat(cond, " && "), prof_path, TRACE_FMT, snap, first))
  dbg:command('go')
end

local function prof_off()
  if prof_state ~= "on" then return end
  prof_state = "stopped"
  dbg:command('trace off')
  dbg:command('wpclear')
  dbg:command('go')
end

if prof_path or timeline_spec then
  -- the RAMWorks bank register is write-only: track it from boot, and
  -- mirror it into debugger variable temp0 so an entry breakpoint's
  -- snapshot (which runs in the debugger, not Lua) can log it
  local entry_mode = prof_path and prof_start:match("^entry:") ~= nil
  A2_RW_TAP = mem:install_write_tap(0xc073, 0xc073, "a2lab_rwbank",
    function(offset, data, mask)
      rwbank = data & 0xff
      if entry_mode and prof_state == "on" and dbg then
        dbg:command(string.format("temp0=%x", rwbank))
      end
    end)
end
if prof_path then
  if prof_start == "boot" then prof_on() end
  if prof_start:match("^entry:") then prof_arm_entry(prof_start) end
  if prof_stop == "done" then
    -- global: a collected tap removes itself
    A2_PROF_STOP_TAP = mem:install_write_tap(mailbox + 4, mailbox + 4, "a2lab_prof_stop",
      function(offset, data, mask)
        -- all four magic bytes: the maux kernel keeps argv strings here
        if (data & 0xff) == 2 and mem:read_u8(mailbox) == 0x41 and mem:read_u8(mailbox + 1) == 0x32
          and mem:read_u8(mailbox + 2) == 0x4c and mem:read_u8(mailbox + 3) == 0x42 then prof_off() end
      end)
  end
end

-- Sparse, non-invasive kernel state transitions alongside debugger profiles.
-- Every range is a write tap. The address and bank disambiguate arrays and
-- per-process marks. Buffer the file so the host does not flush on each tick.
local timeline_registers = os.getenv("A2_TIMELINE_REGISTERS") == "1"
-- Opt-in test-only snapshots: fields NAME:ADDR, and a comma-separated set
-- of timeline event names. Addresses must be ordinary main RAM; callbacks
-- run before the triggering write commits, so its data is in the base row.
local snapshot_spec = os.getenv("A2_TIMELINE_SNAPSHOT")
local snapshot_on = os.getenv("A2_TIMELINE_SNAPSHOT_EVENTS") or ""
local snapshot_fields, snapshot_events = {}, {}
if snapshot_spec and snapshot_spec ~= "" then
  if not timeline_spec then error("A2_TIMELINE_SNAPSHOT requires A2_TIMELINE") end
  for field in snapshot_spec:gmatch("[^,]+") do
    local name, addr = field:match("^([%w_]+):(%x+)$")
    if not name then error("A2_TIMELINE_SNAPSHOT wants NAME:HEXADDR") end
    addr = tonumber(addr, 16)
    if addr < 0x200 or addr >= 0xc000 then error("snapshot needs main RAM $0200-$BFFF") end
    snapshot_fields[#snapshot_fields + 1] = { name = name, addr = addr }
  end
  for name in snapshot_on:gmatch("[^,]+") do snapshot_events[name] = true end
  if not next(snapshot_events) then error("A2_TIMELINE_SNAPSHOT_EVENTS required") end
end
local function timeline_event(name, addr, data)
  timeline:write(string.format("%.9f\t%s\t%04x\t%02x\t%02x\t%04x",
    machine.time:as_double(), name, addr, data & 0xff, rwbank, cpu.state["PC"].value))
  if timeline_registers then
    timeline:write(string.format("\t%02x\t%02x\t%02x\t%02x",
      cpu.state["A"].value, cpu.state["X"].value, cpu.state["Y"].value, cpu.state["P"].value))
  end
  timeline:write("\n")
end
local function timeline_snapshot(trigger)
  if not snapshot_events[trigger] then return end
  -- RAMRD aux would read a process's bank rather than the kernel globals.
  if (mem:read_u8(0xc013) & 0x80) ~= 0 then
    timeline_event("snap_invalid_ramrd", 0xc013, 0x80)
    return
  end
  for _, field in ipairs(snapshot_fields) do
    timeline_event("snap_" .. trigger .. "_" .. field.name, field.addr, mem:read_u8(field.addr))
  end
end
if timeline_spec then
  timeline_active = os.getenv("A2_TIMELINE_BOOT") == "1"
  timeline = assert(io.open(out .. "/timeline.tsv", "w"))
  timeline:write("emulated_seconds\tevent\taddress\tvalue\tbank\tpc")
  if timeline_registers then timeline:write("\ta\tx\ty\tp") end
  timeline:write("\n")
  A2_TIMELINE_TAPS = {}
  for field in timeline_spec:gmatch("[^,]+") do
    local name, lo, len, pc = field:match("^([%w_]+):(%x+):(%x+)@(%x+)$")
    if not name then name, lo, len = field:match("^([%w_]+):(%x+):(%x+)$") end
    if not name then error("A2_TIMELINE wants NAME:HEXADDR:HEXLEN[@HEXPC]: " .. field) end
    local first, size, pc_filter = tonumber(lo, 16), tonumber(len, 16), pc and tonumber(pc, 16)
    if size < 1 or first + size > 0x10000 then error("invalid A2_TIMELINE range: " .. field) end
    A2_TIMELINE_TAPS[#A2_TIMELINE_TAPS + 1] = mem:install_write_tap(first, first + size - 1, name,
      function(offset, data, mask)
        -- A user process can write the same address in its aux bank.
        local bank_status = first < 0x200 and 0xc016 or 0xc014
        if timeline_active and (not pc_filter or cpu.state["PC"].value == pc_filter)
          and (timeline_all_banks or first >= 0xc000 or (mem:read_u8(bank_status) & 0x80) == 0) then
          timeline_event(name, offset, data)
          timeline_snapshot(name)
        end
      end)
  end
end

-- A2_RW_BANKS=N (a power of two, 1-128): make MAME's RamWorks III (rw3,
-- 128 banks) behave like a card that decodes only log2(N) bank-number
-- bits, by masking every $C073 write. Bank number b then selects b mod N,
-- the aliasing a smaller card with fewer decoded lines would show. This is
-- a TEST MODEL for bank-count handling, not a claim about how any real
-- card (the RamWorks IIII in particular) aliases.
local rw_banks = tonumber(os.getenv("A2_RW_BANKS") or "")
if rw_banks then
  if rw_banks < 1 or rw_banks > 128 or (rw_banks & (rw_banks - 1)) ~= 0 then
    error("A2_RW_BANKS: want a power of two 1-128, got " .. tostring(rw_banks))
  end
  local m = rw_banks - 1
  A2_RW_MASK_TAP = mem:install_write_tap(0xc073, 0xc073, "a2lab_rwmask",
    function(offset, data, mask) return data & m end)
end

-- A2_MEMWATCH=1: opt-in external MAME memory observer (zero guest overhead).
-- Tracks RAMWorks bank switches, distinct active user banks, hardware SP HWM
-- ($01FF - min_sp), and LLVM-MOS software SP HWM ($BF00 - min_rc01) per bank.
local memwatch_on = os.getenv("A2_MEMWATCH") == "1"
local mw_bank = 0
local mw_switches = 0
local mw_banks = {}
local function mw_sample()
  local altzp = (mem:read_u8(0xc016) & 0x80) ~= 0
  if not altzp or mw_bank == 0 then return end
  local pc = cpu.state["PC"].value
  if pc < 0x0800 or pc >= 0xff00 then return end
  local b = mw_banks[mw_bank]
  if not b then
    b = { samples = 0, min_hw_sp = 0xff, min_sw_sp = 0xbf00, max_sw_sp = 0 }
    mw_banks[mw_bank] = b
  end
  b.samples = b.samples + 1
  local hwsp = cpu.state["SP"].value & 0xff
  if hwsp < b.min_hw_sp then b.min_hw_sp = hwsp end
  -- Read __rc0/__rc1 (LLVM-MOS soft SP) from active ALTZP page; plausible range $8000..$BF00
  local swsp = mem:read_u8(0x00) | (mem:read_u8(0x01) << 8)
  if swsp >= 0x8000 and swsp <= 0xbf00 then
    if swsp < b.min_sw_sp then b.min_sw_sp = swsp end
    if swsp > b.max_sw_sp then b.max_sw_sp = swsp end
  else
    -- cc65 C software stack pointer lives at ZP $80/$81 (first ZP cell of maux.cfg)
    local ccsp = mem:read_u8(0x80) | (mem:read_u8(0x81) << 8)
    if ccsp >= 0x9000 and ccsp <= 0xbf00 then
      if ccsp < b.min_sw_sp then b.min_sw_sp = ccsp end
      if ccsp > b.max_sw_sp then b.max_sw_sp = ccsp end
    end
  end
end
if memwatch_on then
  local mask_m = rw_banks and (rw_banks - 1) or 0x7f
  A2_MW_TAP = mem:install_write_tap(0xc073, 0xc073, "a2lab_memwatch",
    function(offset, data, mask)
      mw_sample()
      mw_bank = data & mask_m
      mw_switches = mw_switches + 1
    end)
end

-- A2_SSC_FOLLOW_BAUD=N (slot N): retune MAME's null modem whenever the
-- program writes the slot N 6551 control register. This stands in for the
-- host changing its FTDI rate during A2MON baud negotiation; over the TCP
-- bitbanger the host side has no rate of its own. Control bits 0-3 select
-- the rate; 0000 ("16x external clock") is XTAL1/16 = 115200 in MAME's
-- model (an assumption MAME's mos6551.cpp itself labels unknown for a
-- crystal, see docs/research/ssc-115200.md). Every applied change is logged.
local follow_slot = tonumber(os.getenv("A2_SSC_FOLLOW_BAUD") or "")
local baud_log = {}
if follow_slot then
  local tag = string.format(":sl%d:ssc:rs232:null_modem:", follow_slot)
  local tx = machine.ioport.ports[tag .. "RS232_TXBAUD"]
  local rx = machine.ioport.ports[tag .. "RS232_RXBAUD"]
  if not (tx and rx) then error("A2_SSC_FOLLOW_BAUD: no null modem on slot " .. follow_slot) end
  local function field(port)
    for _, f in pairs(port.fields) do return f end
  end
  local txf, rxf = field(tx), field(rx)
  local by_rate = {}
  local names = {}
  for value, name in pairs(txf.settings) do by_rate[tonumber(name)] = value; names[#names + 1] = name end
  table.sort(names)
  local rates = { [0x0] = 115200, [0xE] = 9600, [0xF] = 19200 }
  local ctrl = 0xC08B + follow_slot * 16
  -- A2-946: the tap only logged a *change*, so a run at the device default
  -- could not say what that default was.  Report the map and the live value.
  print(string.format("a2lab: follow baud slot %d, CONTROL tap at $%04X, " ..
                      "null modem rates [%s], current %d",
                      follow_slot, ctrl, table.concat(names, " "), txf.user_value))
  A2_FOLLOW_TAP = mem:install_write_tap(ctrl, ctrl, "a2lab_follow_baud",
    function(offset, data, mask)
      local rate = rates[data & 0x0F]
      local v = rate and by_rate[rate]
      print(string.format("a2lab: CONTROL write %02X -> %s baud (setting %s)",
                          data & 0xFF, tostring(rate), tostring(v)))
      if v and txf.user_value ~= v then
        txf.user_value, rxf.user_value = v, v
        baud_log[#baud_log + 1] = string.format("[%d,%.9f]", rate, machine.time:as_double())
      end
    end)
end

-- A2_SSC_FLOW=N:rts: MAME's null modem on slot N stops sending while the
-- 6551 holds RTS high (it stops at a character boundary; a physical FTDI
-- may send a few more characters, see docs/research/ssc-115200.md).
local flow = os.getenv("A2_SSC_FLOW")
if flow and flow ~= "" then
  local slot, mode = flow:match("^(%d):(%a+)$")
  local values = { off = 0, rts = 1, dtr = 2 }
  local port = slot and machine.ioport.ports[string.format(":sl%s:ssc:rs232:null_modem:FLOW_CONTROL", slot)]
  local field = port and port.fields["Flow Control"]
  if not (field and values[mode]) then error("A2_SSC_FLOW: want N:off|rts|dtr with a null modem, got " .. flow) end
  field.user_value = values[mode]
  print(string.format("a2lab: flow control %s -> user_value %d, port %d", flow, field.user_value, port:read()))
end

local dbg_ssc = os.getenv("A2_DEBUG_SSC") or ""
-- A2-946: the taps used to be pinned to a slot-3 SSC ($C0B8-$C0BA); the
-- live profile's card is in slot 2 ($C0A8-$C0AB), so every tap missed and the
-- log stayed silent.  Follow the slot the caller names (A2_SSC_SLOT, else
-- A2_SSC_FOLLOW_BAUD, else the historical slot 3).
local ssc_slot = tonumber(os.getenv("A2_SSC_SLOT") or os.getenv("A2_SSC_FOLLOW_BAUD") or "3")
local ssc_data = 0xC088 + ssc_slot * 16
if dbg_ssc == "1" or dbg_ssc == "3" then
  local cyc = function() return math.floor(machine.time:as_double() * 1021800) end
  A2_DBG_W = mem:install_write_tap(ssc_data + 2, ssc_data + 2, "dbg_cmd", function(o, d, m)
    print(string.format("CMD %02X @%d pc=%04X", d & 0xff, cyc(), cpu.state["PC"].value)) end)
  A2_DBG_R = mem:install_read_tap(ssc_data + 1, ssc_data + 1, "dbg_stat", function(o, d, m)
    if (d & 0x04) ~= 0 then print(string.format("OVRN stat=%02X @%d pc=%04X", d & 0xff, cyc(), cpu.state["PC"].value)) end end)
end
if dbg_ssc == "2" or dbg_ssc == "3" then -- every received byte the program reads
  local cyc = function() return math.floor(machine.time:as_double() * 1021800) end
  A2_DBG_D = mem:install_read_tap(ssc_data, ssc_data, "dbg_data", function(o, d, m)
    print(string.format("RD %02X @%d pc=%04X", d & 0xff, cyc(), cpu.state["PC"].value)) end)
end
-- Must be global: a collected tap/subscription handle removes itself.
A2_MARK_TAP = mem:install_write_tap(mark_addr, mark_addr, "a2lab_marks",
  function(offset, data, mask)
    local v = data & 0xff
    if timeline and (v == 201 or v == 205 or v == 221) then timeline_active = true end
    if timeline_active and v >= 201 and v <= 240 then timeline_event("mark", offset, v) end
    if prof_path and v == prof_start_mark then prof_on(v) end
    if prof_path and v == prof_stop_mark then prof_off() end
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

local function capture(final)
  -- A2-947: only the *final* capture may stop a running profile.  A live
  -- snapshot (A2_LIVE=1, ctl/snap) calls capture(false) every few wall
  -- seconds, and the old unconditional prof_off stopped the trace at the
  -- first one -- the first A2-947 boot traced 0.15 s of a 180 s workload.
  if prof_path and final then pcall(prof_off) end
  if timeline then timeline:flush() end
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
    '{"complete":%s,"frames":%d,"emu_time":%.6f,"cpu_clock":%d,"pc":%d,"mailbox_addr":%d,"mailbox":"%s","marks":[%s],"baud_changes":[%s],"switches":{%s},"text40":[%s]}\n',
    complete and "true" or "false", frame, machine.time:as_double(), cpu_clock, cpu.state["PC"].value, mailbox,
    table.concat(mb), table.concat(marks, ","), table.concat(baud_log, ","), table.concat(sw, ","), table.concat(jl, ",")))
  f2:close()

  if memwatch_on then
    local parts = {}
    local n_active = 0
    for bid, b in pairs(mw_banks) do
      n_active = n_active + 1
      parts[#parts + 1] = string.format(
        '"%d":{"samples":%d,"hw_hwm":%d,"sw_hwm":%d,"min_hw_sp":%d,"min_sw_sp":%d}',
        bid, b.samples, 256 - b.min_hw_sp, 0xbf00 - b.min_sw_sp, b.min_hw_sp, b.min_sw_sp)
    end
    local fm = io.open(out .. "/memwatch.json", "w")
    fm:write(string.format('{"bank_switches":%d,"distinct_user_banks":%d,"banks":{%s}}\n',
      mw_switches, n_active, table.concat(parts, ",")))
    fm:close()
  end

  machine.video:snapshot()
  -- last, after result.json holds the guest's own softswitch state
  if final then
    for spec in bankdumps:gmatch("[^,]+") do
      local b, st, len = spec:match("(%x+):(%x+):(%x+)")
      b, st, len = tonumber(b, 16), tonumber(st, 16), tonumber(len, 16)
      mem:write_u8(0xc000, 0) -- 80STORE off: RAMRD covers $0400-$07FF too
      mem:write_u8(0xc073, b)
      mem:write_u8(0xc003, 0) -- read aux
      local fh = io.open(string.format("%s/bank%02x_%04x.bin", out, b, st), "wb")
      for a = st, st + len - 1 do fh:write(string.char(mem:read_u8(a))) end
      fh:close()
      mem:write_u8(0xc002, 0) -- read main
    end
  end
end

-- Must be a global: a collected subscription object unsubscribes itself.
A2_FRAME_SUB = emu.add_machine_frame_notifier(function()
  if done then return end
  frame = frame + 1
  if memwatch_on then mw_sample() end
  if prof_path and frame == prof_start_frame then prof_on() end
  if prof_path and frame == prof_stop_frame then prof_off() end
  if caps_field then
    -- Toggle fields flip on a press transition: press on frame 3, release on 6.
    if frame == 3 then caps_field:set_value(1) end
    if frame == 6 then caps_field:clear_value() end
  end
  key_action_step()
  if keys and frame >= key_delay and chunk_i < #chunks then
    if machine.natkeyboard.is_posting or key_act or #key_actions > 0 then
      idle_since = nil
    else
      idle_since = idle_since or frame
      local c = chunks[chunk_i + 1]
      if chunk_i == 0 or frame - idle_since >= c.wait then
        chunk_i = chunk_i + 1
        if c.text ~= "" then post_keys(c.text) end
        typed_at, idle_since = frame, nil
      end
    end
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
    if chunk_i < #chunks or machine.natkeyboard.is_posting or key_act or #key_actions > 0 then return end
    -- post frames count from when the last chunk started typing (for
    -- single-chunk input: from A2_KEY_DELAY, as emu-run budgets it)
    target = math.max(frames, key_delay + post, typed_at + post)
  end
  if frame >= target then
    done = true
    complete = true
    capture(true)
    machine:exit()
  end
end)

-- If MAME stops for any other reason (-seconds_to_run, error, exit file in
-- live mode) before the target frame, still leave a result behind, marked
-- "complete": false, so a short time budget is visible instead of silent.
A2_STOP_SUB = emu.add_machine_stop_notifier(function()
  if not done then
    done = true
    capture(true)
  end
end)
