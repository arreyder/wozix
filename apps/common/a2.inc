; Common Apple IIe / ProDOS 8 definitions for handwritten 65C02 programs.
; Sources: Apple IIe Technical Reference Manual (soft switches, monitor
; entry points), ProDOS 8 Technical Reference Manual (MLI). See
; docs/references/INDEX.md.

; Monitor ROM entry points (valid with ROM mapped at $F800, the default
; for a ProDOS SYS program at entry).
HOME    = $FC58         ; clear text window, cursor home
COUT    = $FDED         ; output char in A (high bit set) via CSW
CROUT   = $FD8E         ; output carriage return
PRBYTE  = $FDDA         ; print A as two hex digits
RDKEY   = $FD0C

; Keyboard
KBD     = $C000         ; read: key (bit 7 = strobe)
KBDSTRB = $C010         ; read/write: clear strobe

; Display soft switches (write or read to toggle unless noted)
CLR80STORE = $C000      ; W
SET80STORE = $C001      ; W
CLR80VID   = $C00C      ; W
SET80VID   = $C00D      ; W
TXTCLR     = $C050      ; graphics
TXTSET     = $C051      ; text
MIXCLR     = $C052      ; full screen
MIXSET     = $C053
LOWSCR     = $C054      ; page 1 (or main with 80STORE)
HISCR      = $C055      ; page 2 (or aux with 80STORE)
LORES      = $C056
HIRES      = $C057
SETAN3     = $C05E      ; AN3 low: enables DHGR when 80VID+HIRES
CLRAN3     = $C05F

; 80-column firmware (enhanced IIe built-in card firmware at $C300)
C3ENTRY = $C300

; ProDOS 8 MLI
MLI     = $BF00
MLI_QUIT = $65

; apple2-lab test mailbox (docs/architecture/test-mailbox.md)
MBOX       = $0300
MBOX_STATE = MBOX+4     ; 1 = running, 2 = done
MBOX_FAILS = MBOX+5
MBOX_TOOL  = MBOX+7     ; 1 = asm, 2 = cc65, 3 = llvm-mos
MBOX_PROG  = MBOX+8     ; program-specific payload
MBOX_MARK  = MBOX+$7C   ; timing mark: harness timestamps every non-zero write
