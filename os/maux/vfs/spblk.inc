; spblk.inc -- public interface of the 65C02 SmartPort block driver
; (os/maux/vfs/spblk.s). M7+ Minix v2 VFS bottom half (A2-550).
;
; Calling convention (assembly ABI; no zero page used by the driver):
;
;   sp_find          in: -            out: C=0 A=slot (1-7), entry patched
;                                         C=1 A=SPE_NOSP
;   sp_status        in: A=unit X=status code, sp_buf -> status list
;                    out: C/A firmware result, X/Y = byte count
;   sp_read_blk512   in: A=unit, sp_blk[0..2] = 24-bit block (lo,mid,hi),
;                        sp_buf -> 512 B main-RAM buffer
;                    out: C=0 ok | C=1 A=error (firmware or SPE_*)
;   sp_write_blk512  same as read; the buffer is the source.
;
; Every call: A, X, Y and the flags N/Z/V are clobbered; I and D are
; restored to the caller's values; C carries the result.
;
; Preconditions enforced (refused with SPE_STATE, firmware not called):
;   ALTZP=0, RAMRD=0, RAMWRT=0. Forced for the call and restored:
;   SLOTCXROM (INTCXROM off) and, when 80STORE=1, PAGE2=0 so the slot
;   firmware's screen-hole scratch bytes land in main RAM.
; The buffer must lie wholly in main RAM $0200-$BFFF (SPE_BUF otherwise).
;
; Units: SmartPort unit 0 addresses the host (STATUS code 0 returns the
; device count); devices are units 1..n.
;
; Zero page: the driver uses none, but the slot firmware may. MAME 0.285
; a2sd (A2-550) changed $42 and $45-$47 on READ/WRITE, i.e. the ProDOS
; block-driver scratch range $42-$47: callers must treat $42-$47 as
; clobbered by every call (as they already are by ProDOS MLI block I/O).
; Measured on the same run: 512 B READ ~8.8 ms, WRITE ~8.7 ms emulated.

SPE_NOSP    = $F1   ; no SmartPort firmware found / sp_find not run
SPE_STATE   = $F2   ; ALTZP, RAMRD or RAMWRT set at entry
SPE_BUF     = $F3   ; buffer outside main RAM $0200-$BFFF

SP_CMD_STATUS = $00
SP_CMD_READ   = $01
SP_CMD_WRITE  = $02

        .global sp_find, sp_status, sp_read_blk512, sp_write_blk512
        .global sp_slot, sp_entry, sp_unit, sp_buf, sp_blk
