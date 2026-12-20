/* wozix_mli.c -- compact 65C02 RO Minix v2 reader + WOZ_MLI dispatcher
 * for the Wozix-128 dedicated image (A2-1201).
 *
 * Replaces the payload's C Minix core (mx_*, 1 KiB cache slot, readdir)
 * with hand asm. Hook: wz_boot_register installs `jmp wz_mli` at $0168
 * (the page-1 P1_AUXCALL window vfs_call jsr's); the kernel MLI lane
 * (direct.s dv_mli -> dv_send -> vfs_call) arrives here with Main
 * mapping, I=1, the 8-byte request already exchanged into $BF10:
 *   $BF10 cmd, $BF12/$BF13 parameter-list address (Main), $BF14 pid...
 * Return: A = ProDOS error (0 ok). ZP $00-$1F is saved/restored here
 * (the Bank-59 entry does the same), every other ZP byte is untouched.
 *
 * Commands: $C4 GET_FILE_INFO, $C8 OPEN, $CA READ, $CC CLOSE, $CE
 * SET_MARK, $CF GET_MARK, $D1 GET_EOF. Anything else -> $01 (bad call).
 * Read-only; v2 inodes, 7 direct zones + single indirect (<= 263 KiB);
 * 16-bit zone numbers (volumes < 64 Ki zones); ProDOS paths are
 * absolute Pascal strings (the kernel canonicalises spawn paths).
 *
 * Block I/O: kernel sp_read_blk512 (WOZ_SP_*, wozbind.h) into the
 * $0800 bounce, used in place -- no payload cache, no block copy.
 * A 128-byte ring (wz_tr) records the last 64 (cmd,err) pairs for
 * EMU diagnosis.
 */
#include <stdint.h>

#ifdef WOZ_SP_KERNEL
#include "wozbind.h"
#endif
#ifndef WOZ_SP_READFN
#define WOZ_SP_READFN 0
#endif
#ifndef WOZ_SP_BUF
#define WOZ_SP_BUF 0
#endif
#ifndef WOZ_SP_BLK
#define WOZ_SP_BLK 0
#endif

#define WZ_STR_(x) #x
#define WZ_STR(x) WZ_STR_(x)

/* Slot layout (28 B used, 32 B stride): ino(2) pos(3) size(3) mode(2)
 * gid(2) zone[7](14) ind(2). */
__asm__(
    ".set WZ_SPREAD, " WZ_STR(WOZ_SP_READFN) "\n"
    ".set WZ_SPBUF, " WZ_STR(WOZ_SP_BUF) "\n"
    ".set WZ_SPBLK, " WZ_STR(WOZ_SP_BLK) "\n"

    /* ---- BSS ---- */
    ".section .bss.wz_mli_cells,\"aw\",@nobits\n"
    ".globl wz_mli_cells\n"
    "wz_mli_cells:\n"
    "wz_unit: .space 1\n"
    "wz_fsb: .space 3\n"
    "wz_itab: .space 2\n"
    "wz_nlen: .space 1\n"
    "wz_esz: .space 1\n"
    "wz_tcmd: .space 1\n"
    "wz_err: .space 1\n"
    "wz_tri: .space 1\n"
    ".globl wz_tr\n"
    "wz_tr: .space 128\n"
    "wz_comp: .space 32\n"
    "wz_zps: .space 32\n"
    "wz_w: .space 32\n"
    "wz_fd: .space 128\n"

    /* ---- const tables / slot pointers ---- */
    ".section .rodata.wz_mli_tab,\"a\",@progbits\n"
    "wz_pw: .word wz_w\n"
    "wz_pfd: .word wz_fd\n"
    /* inode byte offsets -> slot bytes 5..27: size, mode, gid, zones, ind */
    "wz_ldmap: .byte 8,9,10,0,1,6,7,24,25,28,29,32,33,36,37,40,41,44,45,48,49,52,53\n"

    ".section .text.wz_mli,\"ax\",@progbits\n"

    /* ---- sp_rd: $00-$02 = FS-relative 512 B block -> $0800; C=1 err ---- */
    "wz_sp_rd:\n"
    "\tclc\n"
    "\tlda $00\n\tadc wz_fsb\n\tsta WZ_SPBLK\n"
    "\tlda $01\n\tadc wz_fsb+1\n\tsta WZ_SPBLK+1\n"
    "\tlda $02\n\tadc wz_fsb+2\n\tsta WZ_SPBLK+2\n"
    "\tstz WZ_SPBUF\n\tlda #8\n\tsta WZ_SPBUF+1\n"
    "\tlda wz_unit\n"
    "\tjmp WZ_SPREAD\n"

    /* ---- rdz: A = half (0/1), $08/$09 = zone; zone 0 = hole (zeros) ---- */
    "wz_rdz:\n"
    "\tsta $03\n"
    "\tlda $08\n\tora $09\n\tbeq wz_hole\n"
    "\tlda $08\n\tasl a\n\tora $03\n\tsta $00\n"
    "\tlda $09\n\trol a\n\tsta $01\n"
    "\tlda #0\n\trol a\n\tsta $02\n"
    "\tjmp wz_sp_rd\n"
    "wz_hole:\n"
    "\ttay\n"
    "wz_hz:\tsta $0800,y\n\tsta $0900,y\n\tiny\n\tbne wz_hz\n"
    "\tclc\n\trts\n"

    /* ---- bmap: slot $0C/$0D, idx $06/$07 -> zone $08/$09; C=1 err ---- */
    "wz_bmap:\n"
    "\tlda $07\n\tbne wz_bm_ind\n"
    "\tlda $06\n\tcmp #7\n\tbcs wz_bm_ind\n"
    "\tasl a\n\tclc\n\tadc #12\n\ttay\n"
    "\tlda ($0C),y\n\tsta $08\n\tiny\n\tlda ($0C),y\n\tsta $09\n"
    "\tclc\n\trts\n"
    "wz_bm_ind:\n"
    "\tsec\n\tlda $06\n\tsbc #7\n\tsta $1A\n\tlda $07\n\tsbc #0\n\tbne wz_bm_err\n"
    "\tldy #26\n\tlda ($0C),y\n\tsta $08\n\tiny\n\tlda ($0C),y\n\tsta $09\n"
    "\tora $08\n\tbeq wz_bm_hole\n"
    "\tlda $1A\n\tasl a\n\tlda #0\n\trol a\n"
    "\tjsr wz_rdz\n\tbcs wz_bm_err\n"
    "\tlda $1A\n\tand #$7F\n\tasl a\n\tasl a\n\ttay\n\tlda #8\n\tadc #0\n"
    "\tsty $0E\n\tsta $0F\n"
    "\tldy #0\n\tlda ($0E),y\n\tsta $08\n\tiny\n\tlda ($0E),y\n\tsta $09\n"
    "\tclc\n\trts\n"
    "wz_bm_hole:\n"
    "\tstz $08\n\tstz $09\n\tclc\n\trts\n"
    "wz_bm_err:\n"
    "\tsec\n\trts\n"

    /* ---- ldino: $04/$05 = inode number -> wz_w; C=1 err ---- */
    "wz_ldino:\n"
    "\tsec\n\tlda $04\n\tsbc #1\n\tsta $06\n\tlda $05\n\tsbc #0\n\tsta $07\n"
    "\tlda $06\n\tand #7\n\tsta $03\n"
    "\tlsr $07\n\tror $06\n\tlsr $07\n\tror $06\n\tlsr $07\n\tror $06\n"
    "\tclc\n\tlda $06\n\tadc wz_itab\n\tsta $00\n"
    "\tlda $07\n\tadc wz_itab+1\n\tsta $01\n"
    "\tlda #0\n\trol a\n\tsta $02\n"
    "\tjsr wz_sp_rd\n\tbcs wz_ld_err\n"
    "\tlda $03\n\tlsr a\n\tlsr a\n\tclc\n\tadc #8\n\tsta $0F\n"
    "\tlda $03\n\tand #3\n\tlsr a\n\tror a\n\tror a\n\tsta $0E\n"
    "\tldx #22\n"
    "wz_ld_l:\tldy wz_ldmap,x\n\tlda ($0E),y\n\tsta wz_w+5,x\n\tdex\n\tbpl wz_ld_l\n"
    "\tlda $04\n\tsta wz_w\n\tlda $05\n\tsta wz_w+1\n"
    "\tstz wz_w+2\n\tstz wz_w+3\n\tstz wz_w+4\n"
    "\tclc\n\trts\n"
    "wz_ld_err:\n"
    "\tsec\n\tlda #$27\n\trts\n"

    /* ---- blks: slot $0C/$0D -> $18/$19 = ceil(size/512) ---- */
    "wz_blks:\n"
    "\tldy #5\n\tlda ($0C),y\n\tclc\n\tadc #$FF\n"
    "\tiny\n\tlda ($0C),y\n\tadc #1\n\tsta $18\n"
    "\tiny\n\tlda ($0C),y\n\tadc #0\n\tlsr a\n\tsta $19\n"
    "\tlda $18\n\tror a\n\tsta $18\n\trts\n"

    /* ---- scan: wz_w directory for wz_comp -> $04/$05; C=1 A=err ---- */
    "wz_scan:\n"
    "\tlda wz_pw\n\tsta $0C\n\tlda wz_pw+1\n\tsta $0D\n"
    "\tjsr wz_blks\n"
    "\tstz $14\n\tstz $15\n"
    "wz_sc_blk:\n"
    "\tlda $15\n\tcmp $19\n\tbcc wz_sc_go\n\tbne wz_sc_nf\n"
    "\tlda $14\n\tcmp $18\n\tbcs wz_sc_nf\n"
    "wz_sc_go:\n"
    "\tlda $15\n\tlsr a\n\tsta $07\n\tlda $14\n\tror a\n\tsta $06\n"
    "\tlda #0\n\trol a\n\tsta $1E\n"
    "\tjsr wz_bmap\n\tbcs wz_sc_io\n"
    "\tlda $1E\n\tjsr wz_rdz\n\tbcs wz_sc_io\n"
    "\tstz $0E\n\tlda #8\n\tsta $0F\n"
    "wz_sc_ent:\n"
    "\tldy #0\n\tlda ($0E),y\n\tiny\n\tora ($0E),y\n\tbeq wz_sc_next\n"
    "\tldy #2\n\tldx #0\n"
    "wz_sc_cmp:\n"
    "\tlda ($0E),y\n\tcmp wz_comp,x\n\tbne wz_sc_next\n"
    "\tcmp #0\n\tbeq wz_sc_hit\n"
    "\tiny\n\tinx\n\tcpx wz_nlen\n\tbcc wz_sc_cmp\n"
    "\tlda wz_comp,x\n\tbne wz_sc_next\n"
    "wz_sc_hit:\n"
    "\tldy #0\n\tlda ($0E),y\n\tsta $04\n\tiny\n\tlda ($0E),y\n\tsta $05\n"
    "\tclc\n\trts\n"
    "wz_sc_next:\n"
    "\tlda $0E\n\tclc\n\tadc wz_esz\n\tsta $0E\n\tbcc wz_sc_nc\n\tinc $0F\n"
    "wz_sc_nc:\n"
    "\tlda $0F\n\tcmp #$0A\n\tbcc wz_sc_ent\n"
    "\tinc $14\n\tbne wz_sc_blk\n\tinc $15\n\tbra wz_sc_blk\n"
    "wz_sc_nf:\n"
    "\tsec\n\tlda #$46\n\trts\n"
    "wz_sc_io:\n"
    "\tsec\n\tlda #$27\n\trts\n"

    /* ---- walk: $0A/$0B = Pascal path -> wz_w; C=1 A=err ---- */
    "wz_adv:\n"
    "\tinc $0A\n\tbne wz_adv1\n\tinc $0B\n"
    "wz_adv1:\n"
    "\tdec $1B\n\trts\n"
    "wz_lookup:\n"
    "\tldy #0\n\tlda ($0A),y\n\tsta $1B\n\tbne wz_lk_ok\n"
    "\tsec\n\tlda #$40\n\trts\n"
    "wz_lk_ok:\n"
    "\tjsr wz_adv0\n"
    "\tlda #1\n\tsta $04\n\tstz $05\n\tjsr wz_ldino\n\tbcs wz_lk_ret\n"
    "wz_lk_skip:\n"
    "\tlda $1B\n\tbeq wz_lk_done\n"
    "\tldy #0\n\tlda ($0A),y\n\tand #$7F\n\tcmp #$2F\n\tbne wz_lk_comp\n"
    "\tjsr wz_adv\n\tbra wz_lk_skip\n"
    "wz_lk_comp:\n"
    "\tldx #0\n"
    "wz_lk_cc:\n"
    "\tlda $1B\n\tbeq wz_lk_cend\n"
    "\tldy #0\n\tlda ($0A),y\n\tand #$7F\n\tcmp #$2F\n\tbeq wz_lk_cend\n"
    "\tcpx #31\n\tbcs wz_lk_nf\n"
    "\tsta wz_comp,x\n\tinx\n\tjsr wz_adv\n\tbra wz_lk_cc\n"
    "wz_lk_cend:\n"
    "\tlda #0\n\tsta wz_comp,x\n"
    "\tlda wz_w+9\n\tand #$F0\n\tcmp #$40\n\tbne wz_lk_nf\n"
    "\tjsr wz_scan\n\tbcs wz_lk_ret\n"
    "\tjsr wz_ldino\n\tbcc wz_lk_skip\n"
    "wz_lk_ret:\n"
    "\trts\n"
    "wz_lk_nf:\n"
    "\tsec\n\tlda #$46\n\trts\n"
    "wz_lk_done:\n"
    "\tclc\n\tlda #0\n\trts\n"
    /* wz_adv0: step past the length byte without touching $1B */
    "wz_adv0:\n"
    "\tinc $0A\n\tbne wz_adv01\n\tinc $0B\n"
    "wz_adv01:\n"
    "\trts\n"

    /* ---- slot from plist ref (+1): $0C/$0D; C=1 A=$43 ---- */
    "wz_getfd:\n"
    "\tldy #1\n\tlda ($1C),y\n\tbeq wz_gf_bad\n"
    "\tsec\n\tsbc #1\n\tcmp #4\n\tbcs wz_gf_bad\n"
    "\tasl a\n\tasl a\n\tasl a\n\tasl a\n\tasl a\n"
    "\tclc\n\tadc wz_pfd\n\tsta $0C\n\tlda wz_pfd+1\n\tadc #0\n\tsta $0D\n"
    "\tldy #0\n\tlda ($0C),y\n\tiny\n\tora ($0C),y\n\tbeq wz_gf_bad\n"
    "\tclc\n\trts\n"
    "wz_gf_bad:\n"
    "\tsec\n\tlda #$43\n\trts\n"

    /* ---- path at plist+1/+2 -> wz_w ---- */
    "wz_pathw:\n"
    "\tldy #1\n\tlda ($1C),y\n\tsta $0A\n\tiny\n\tlda ($1C),y\n\tsta $0B\n"
    "\tjmp wz_lookup\n"

    /* ---- $C4 GET_FILE_INFO ---- */
    "wz_gfi:\n"
    "\tjsr wz_pathw\n\tbcc wz_gi_go\n\trts\n"
    "wz_gi_go:\n"
    "\tlda wz_pw\n\tsta $0C\n\tlda wz_pw+1\n\tsta $0D\n"
    "\tldy #3\n"
    "\tlda #$21\n\tbit wz_w+8\n\tbpl wz_gi_a\n\tlda #$E3\n"
    "wz_gi_a:\n\tsta ($1C),y\n"
    "\tlda wz_w+9\n\tand #$F0\n\tcmp #$40\n\tbne wz_gi_f\n"
    "\tldx #$0F\n\tlda #$0D\n\tbra wz_gi_t\n"
    "wz_gi_f:\n"
    "\tldx #4\n\tlda wz_w+8\n\tand #$49\n\tbeq wz_gi_s\n\tldx #6\n"
    "wz_gi_s:\n\tlda #1\n"
    "wz_gi_t:\n"
    "\tpha\n\ttxa\n\tiny\n\tsta ($1C),y\n"
    "\tlda wz_w+10\n\tiny\n\tsta ($1C),y\n"
    "\tlda wz_w+11\n\tiny\n\tsta ($1C),y\n"
    "\tpla\n\tiny\n\tsta ($1C),y\n"
    "\tjsr wz_blks\n"
    "\tldy #7\n"
    "\tlda $18\n\tiny\n\tsta ($1C),y\n"
    "\tlda $19\n\tiny\n\tsta ($1C),y\n"
    "\tlda #0\n\tldx #8\n"
    "wz_gi_z:\n\tiny\n\tsta ($1C),y\n\tdex\n\tbne wz_gi_z\n"
    "\tlda #0\n\trts\n"

    /* ---- $C8 OPEN ---- */
    "wz_open:\n"
    "\tldx #0\n"
    "wz_op_f:\n"
    "\tlda wz_fd,x\n\tora wz_fd+1,x\n\tbeq wz_op_free\n"
    "\ttxa\n\tclc\n\tadc #32\n\ttax\n\tcpx #128\n\tbcc wz_op_f\n"
    "\tlda #$42\n\trts\n"
    "wz_op_free:\n"
    "\tphx\n"
    "\tjsr wz_pathw\n"
    "\tplx\n"
    "\tbcs wz_ret\n"
    "\tlda wz_w+9\n\tand #$F0\n\tcmp #$40\n\tbne wz_op_file\n"
    "\tlda #$ED\n\trts\n"
    "wz_op_file:\n"
    "\ttxa\n\tpha\n"
    "\tldy #0\n"
    "wz_op_c:\n"
    "\tlda wz_w,y\n\tsta wz_fd,x\n\tinx\n\tiny\n\tcpy #28\n\tbne wz_op_c\n"
    "\tpla\n\tlsr a\n\tlsr a\n\tlsr a\n\tlsr a\n\tlsr a\n"
    "\tclc\n\tadc #1\n"
    "\tldy #5\n\tsta ($1C),y\n"
    "\tlda #0\n"
    "wz_ret:\n"
    "\trts\n"

    /* ---- $CA READ: ref, buf(2), req(2), transferred(2) ---- */
    "wz_read:\n"
    "\tjsr wz_getfd\n\tbcs wz_ret\n"
    "\tldy #2\n\tlda ($1C),y\n\tsta $10\n\tiny\n\tlda ($1C),y\n\tsta $11\n"
    "\tiny\n\tlda ($1C),y\n\tsta $12\n\tiny\n\tlda ($1C),y\n\tsta $13\n"
    "\tstz $14\n\tstz $15\n"
    "\tlda $12\n\tora $13\n\tsta $1E\n"
    "\tstz $03\n"
    "wz_rd_lp:\n"
    "\tlda $12\n\tora $13\n\tbne wz_rd_go\n\tjmp wz_rd_fin\n"
    "wz_rd_go:\n"
    /* rem = size - pos (24-bit) -> $1A,$1B and hi in $03 */
    "\tsec\n"
    "\tldy #5\n\tlda ($0C),y\n\tldy #2\n\tsbc ($0C),y\n\tsta $1A\n"
    "\tldy #6\n\tlda ($0C),y\n\tldy #3\n\tsbc ($0C),y\n\tsta $1B\n"
    "\tldy #7\n\tlda ($0C),y\n\tldy #4\n\tsbc ($0C),y\n\tbcs wz_rd_p\n\tjmp wz_rd_fin\n"
    "wz_rd_p:\n"
    "\tsta $03\n\tora $1A\n\tora $1B\n\tbne wz_rd_q\n\tjmp wz_rd_fin\n"
    "wz_rd_q:\n"
    /* n = 512 - (pos & 511) */
    "\tldy #2\n\tlda ($0C),y\n\tsta $16\n"
    "\tiny\n\tlda ($0C),y\n\tand #1\n\tsta $17\n"
    "\tsec\n\tlda #0\n\tsbc $16\n\tsta $18\n\tlda #2\n\tsbc $17\n\tsta $19\n"
    /* n = min(n, req) */
    "\tlda $13\n\tcmp $19\n\tbcc wz_rd_ur\n\tbne wz_rd_c1\n"
    "\tlda $12\n\tcmp $18\n\tbcs wz_rd_c1\n"
    "wz_rd_ur:\n"
    "\tlda $12\n\tsta $18\n\tlda $13\n\tsta $19\n"
    "wz_rd_c1:\n"
    /* n = min(n, rem) when rem < 64 Ki */
    "\tlda $03\n\tbne wz_rd_c2\n"
    "\tlda $1B\n\tcmp $19\n\tbcc wz_rd_um\n\tbne wz_rd_c2\n"
    "\tlda $1A\n\tcmp $18\n\tbcs wz_rd_c2\n"
    "wz_rd_um:\n"
    "\tlda $1A\n\tsta $18\n\tlda $1B\n\tsta $19\n"
    "wz_rd_c2:\n"
    /* zone idx = pos >> 10, half = (pos >> 9) & 1 */
    "\tldy #4\n\tlda ($0C),y\n\tsta $07\n"
    "\tdey\n\tlda ($0C),y\n\tsta $06\n"
    "\tlsr a\n\tand #1\n\tsta $1F\n"
    "\tlsr $07\n\tror $06\n\tlsr $07\n\tror $06\n"
    "\tjsr wz_bmap\n\tbcs wz_rd_io\n"
    "\tlda $1F\n\tjsr wz_rdz\n\tbcs wz_rd_io\n"
    /* copy n bytes from $0800 + off to buf */
    "\tlda $18\n\tsta $1A\n\tlda $19\n\tsta $1B\n"
    "\tclc\n\tlda $17\n\tadc #8\n\tsta $17\n"
    "\tldy #0\n"
    "wz_rd_cp:\n"
    "\tlda ($16),y\n\tsta ($10),y\n\tiny\n\tbne wz_rd_cs\n\tinc $17\n\tinc $11\n"
    "wz_rd_cs:\n"
    "\tlda $18\n\tbne wz_rd_d\n\tdec $19\n"
    "wz_rd_d:\n"
    "\tdec $18\n\tlda $18\n\tora $19\n\tbne wz_rd_cp\n"
    "\ttya\n\tclc\n\tadc $10\n\tsta $10\n\tbcc wz_rd_nb\n\tinc $11\n"
    "wz_rd_nb:\n"
    "\tclc\n\tlda $14\n\tadc $1A\n\tsta $14\n\tlda $15\n\tadc $1B\n\tsta $15\n"
    "\tsec\n\tlda $12\n\tsbc $1A\n\tsta $12\n\tlda $13\n\tsbc $1B\n\tsta $13\n"
    "\tldy #2\n\tlda ($0C),y\n\tclc\n\tadc $1A\n\tsta ($0C),y\n"
    "\tiny\n\tlda ($0C),y\n\tadc $1B\n\tsta ($0C),y\n"
    "\tiny\n\tlda ($0C),y\n\tadc #0\n\tsta ($0C),y\n"
    "\tjmp wz_rd_lp\n"
    "wz_rd_io:\n"
    "\tldx #$27\n\tbra wz_rd_out\n"
    "wz_rd_fin:\n"
    "\tldx #0\n"
    "wz_rd_out:\n"
    "\tldy #6\n\tlda $14\n\tsta ($1C),y\n\tiny\n\tlda $15\n\tsta ($1C),y\n"
    "\ttxa\n\tbne wz_rd_ret\n"
    "\tlda $14\n\tora $15\n\tbne wz_rd_ok\n"
    "\tlda $1E\n\tbeq wz_rd_ok\n"
    "\tlda #$4C\n\trts\n"
    "wz_rd_ok:\n"
    "\tlda #0\n"
    "wz_rd_ret:\n"
    "\trts\n"

    /* ---- $CC CLOSE (ref 0 = all) ---- */
    "wz_close:\n"
    "\tldy #1\n\tlda ($1C),y\n\tbeq wz_cl_all\n"
    "\tjsr wz_getfd\n\tbcs wz_cl_ret\n"
    "\tldy #0\n\tlda #0\n\tsta ($0C),y\n\tiny\n\tsta ($0C),y\n"
    "wz_cl_ret:\n"
    "\trts\n"
    "wz_cl_all:\n"
    "\tldx #127\n\tlda #0\n"
    "wz_cl_z:\n\tsta wz_fd,x\n\tdex\n\tbpl wz_cl_z\n"
    "\trts\n"

    /* ---- $D1 GET_EOF / $CF GET_MARK / $CE SET_MARK ---- */
    "wz_geteof:\n"
    "\tldx #5\n\tbra wz_gm\n"
    "wz_getmark:\n"
    "\tldx #2\n"
    "wz_gm:\n"
    "\tstx $1E\n\tjsr wz_getfd\n\tbcs wz_cl_ret\n"
    "\tldy $1E\n\tlda ($0C),y\n\tsta $1A\n"
    "\tiny\n\tlda ($0C),y\n\tsta $1B\n"
    "\tiny\n\tlda ($0C),y\n\tsta $03\n"
    "\tldy #2\n\tlda $1A\n\tsta ($1C),y\n"
    "\tiny\n\tlda $1B\n\tsta ($1C),y\n"
    "\tiny\n\tlda $03\n\tsta ($1C),y\n"
    "\tlda #0\n\trts\n"
    "wz_setmark:\n"
    "\tjsr wz_getfd\n\tbcs wz_cl_ret\n"
    "\tldy #2\n\tlda ($1C),y\n\tsta $1A\n"
    "\tiny\n\tlda ($1C),y\n\tsta $1B\n"
    "\tiny\n\tlda ($1C),y\n\tsta $03\n"
    "\tldy #2\n\tlda $1A\n\tsta ($0C),y\n"
    "\tiny\n\tlda $1B\n\tsta ($0C),y\n"
    "\tiny\n\tlda $03\n\tsta ($0C),y\n"
    "\tlda #0\n\trts\n"

    /* ---- WOZ_MLI entry (jmp from $0168; RTS returns to vfs_call) ---- */
    ".globl wz_mli\n"
    "wz_mli:\n"
    "\tjsr wz_zsave\n"
    "\tlda $BF12\n\tsta $1C\n\tlda $BF13\n\tsta $1D\n"
    "\tlda $BF10\n\tsta wz_tcmd\n"
    "\tcmp #$C4\n\tbne wz_m1\n\tjsr wz_gfi\n\tbra wz_ml_out\n"
    "wz_m1:\tcmp #$C8\n\tbne wz_m2\n\tjsr wz_open\n\tbra wz_ml_out\n"
    "wz_m2:\tcmp #$CA\n\tbne wz_m3\n\tjsr wz_read\n\tbra wz_ml_out\n"
    "wz_m3:\tcmp #$CC\n\tbne wz_m4\n\tjsr wz_close\n\tbra wz_ml_out\n"
    "wz_m4:\tcmp #$D1\n\tbne wz_m5\n\tjsr wz_geteof\n\tbra wz_ml_out\n"
    "wz_m5:\tcmp #$CF\n\tbne wz_m6\n\tjsr wz_getmark\n\tbra wz_ml_out\n"
    "wz_m6:\tcmp #$CE\n\tbne wz_m7\n\tjsr wz_setmark\n\tbra wz_ml_out\n"
    "wz_m7:\tlda #1\n"
    "wz_ml_out:\n"
    "\tsta wz_err\n"
    "\tldx wz_tri\n\tlda wz_tcmd\n\tsta wz_tr,x\n\tlda wz_err\n\tsta wz_tr+1,x\n"
    "\tinx\n\tinx\n\ttxa\n\tand #127\n\tsta wz_tri\n"
    "\tjsr wz_zrest\n"
    "\tlda wz_err\n\trts\n"

    /* ZP $00-$1F save/restore (the Bank-59 entry does the same; also keeps
     * the C callee-saved imaginary registers intact for harness callers) */
    "wz_zsave:\n"
    "\tldx #31\n"
    "wz_zs_l:\tlda $00,x\n\tsta wz_zps,x\n\tdex\n\tbpl wz_zs_l\n"
    "\trts\n"
    "wz_zrest:\n"
    "\tldx #31\n"
    "wz_zr_l:\tlda wz_zps,x\n\tsta $00,x\n\tdex\n\tbpl wz_zr_l\n"
    "\trts\n"

    /* ---- exec/exit hook placeholder: registers untouched ---- */
    ".globl wz_hook_nop\n"
    "wz_hook_nop:\n"
    "\trts\n"

    /* ---- wz_mount: BI-driven, tail-called by woz_slim_mount ---- */
    ".globl wz_mount\n"
    "wz_mount:\n"
    "\tjsr wz_zsave\n"
    "\tlda $030B\n\tsta wz_unit\n"
    "\tlda $0310\n\tsta wz_fsb\n\tlda $0311\n\tsta wz_fsb+1\n\tlda $0312\n\tsta wz_fsb+2\n"
    "\tlda #2\n\tsta $00\n\tstz $01\n\tstz $02\n"
    "\tjsr wz_sp_rd\n\tbcs wz_mt_fail\n"
    "\tlda $0811\n\tcmp #$24\n\tbne wz_mt_fail\n"
    "\tlda $0810\n\tldx #14\n\tcmp #$68\n\tbeq wz_mt_ok\n"
    "\tldx #30\n\tcmp #$78\n\tbne wz_mt_fail\n"
    "wz_mt_ok:\n"
    "\tstx wz_nlen\n\ttxa\n\tclc\n\tadc #2\n\tsta wz_esz\n"
    "\tclc\n\tlda $0804\n\tadc $0806\n\tsta $1A\n\tlda $0805\n\tadc $0807\n\tsta $1B\n"
    "\tasl $1A\n\trol $1B\n"
    "\tlda $1A\n\tclc\n\tadc #4\n\tsta wz_itab\n\tlda $1B\n\tadc #0\n\tsta wz_itab+1\n"
    "\tjsr wz_zrest\n"
    "\tlda #0\n\ttax\n\tclc\n\trts\n"
    "wz_mt_fail:\n"
    "\tbra wz_mt_fail\n"
    ".text\n");

void wz_mli(void);
int wz_mount(void);
