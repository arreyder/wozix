; drv.inc -- the layout of a boot-time micro-driver, /lib/drv/NAME.drv (A2-929).
;
; A .drv file is a flat image linked for an address in the language card's
; free high RAM ($E200-$FEFF) and starts with the 24-byte header below. __init
; (os/maux/direct/direct.s) reads /lib/drv at boot, checks each header, copies
; the image to its link address and calls its init with the card read- and
; write-enabled. See "Micro-drivers" in os/maux/direct/README.md for the
; contract (registers, what init may touch, the result record).
;
;   +0   "A2DV"
;   +4   version, 1
;   +5   flags      DRVF_RESIDENT: the image stays in the card after init
;   +6   type       DRVT_*: what init's result record means
;   +7   0
;   +8   u16 load   the address the first byte of the file is linked at
;   +10  u16 size   bytes in the file, header included
;   +12  u16 init   address of init (inside the image)
;   +14  u16 entry  address of the driver's own entry, or 0 (inside the image)
;   +16  name       8 bytes, NUL padded (the file's name before ".drv")
DRV_HDRLEN    = 24
DRV_VERSION   = 1
DRV_BASE      = $E200                   ; the arena: $E200-$FEFF ($E000-$E0BF is COPYIN_LC)
DRV_TOP       = $FF00

DRVF_RESIDENT = $01

DRVT_GENERIC  = 0                       ; init's result record is just a text
DRVT_RTC      = 1                       ; ... and starts with Unix seconds

; drv_header "name", type, flags, init, entry: the first thing in the image,
; with `drv_base` before it and `drv_end` (the label after the last byte) set
; by the driver.
.macro drv_header name, type, flags, init, entry
drv_base:
        .byte "A2DV", DRV_VERSION, flags, type, 0
        .word drv_base, drv_end - drv_base, init, entry
        .byte name
        .res 8 - .strlen(name)
.endmacro
