# Recovering a crashed Apple IIe without touching it

What A2MON can and cannot recover from remotely, as built (2026-11-30).
Verified in MAME only (cases `a2mon`, `a2monr`, `a2monr-reloc`); nothing
here has run on the real machine.

| failure | foreground A2MON (owns the machine) | resident A2MONR (under BASIC.SYSTEM) | still needs a hardware reset? |
|---|---|---|---|
| BRK in code the host CALLed | FAULT reply with registers; monitor continues | same (hook restores ProDOS's language-card mapping first) | no |
| BRK in the running program (a jump into zeroed memory, `CALL` to a wild address, most crashes into `$00` bytes) | n/a (nothing else runs) | recorded and PARKED with interrupts on: host reads FAULT, PEEKs memory, then RESUMEs (BASIC warm start, or jump e.g. to `$C700` to reboot from a slot) | no |
| infinite loop with interrupts enabled | n/a | the monitor still answers (PEEK/POKE work), but cannot redirect the loop: there is no "break in" yet (it would have to find the interrupted PC under ProDOS's and the ROM's interrupt frames) | yes, unless the host can POKE the loop to a BRK |
| loop or wait with interrupts disabled (`SEI`), or a crash that leaves I set | dead | dead | **yes** |
| program overwrote the monitor, `$3F0` (BRKV), `$3FE` or ProDOS's interrupt table, or the 6551 settings | dead or misbehaving | dead or misbehaving | **yes** |
| language card left mapped so `$FFFE` is not ProDOS's handler | n/a | IRQs never reach the monitor | **yes** |
| Ctrl-Reset / RESET | gone (A2MON.SYSTEM must be restarted) | ProDOS runs its reset path; the 6551 is reset (RX IRQ off), so the monitor goes deaf until re-armed | yes, or BRUN A2MONR again |
| hardware hang (bus contention, a card holding /RDY) | dead | dead | **yes** (power) |

A remote reset line (BACKLOG E4) is the only answer to the "yes" rows; it
waits on hardware and is not built.

How the park works: the ROM's BREAK routine saves the registers and jumps
through BRKV with I set. A2MONR's hook records them (plus the soft
switches and 8 stack bytes), then loops with interrupts enabled: the 6551
receive IRQ still reaches ProDOS's dispatcher and the monitor, which runs
commands as usual. RESUME sets a flag the loop polls; the loop then resets
the stack and the memory switches and jumps. A key pressed at the machine
hands over to the previous BRKV handler (the Monitor), so someone sitting
at the keyboard sees the stock behaviour.

MCP: `apple2_fault`, `apple2_resume` (lease, audit). Protocol:
docs/architecture/serial-protocol.md.
