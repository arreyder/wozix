; b59img_vfs.s -- the REAL bound Bank-59 VFS image (bank59_vfs.bin, built by
; scripts/test-m7-vfs-e2e.sh from bank59_entry.c + vfs_disp.c + minix_rw.c +
; minix_ro.c + b59stub.o + b59p1.o), loaded into RamWorks bank 59 at $0200 by
; the e2e loader (A2-580).
        .segment "B59IMG"
        .incbin "bank59_vfs.bin"
