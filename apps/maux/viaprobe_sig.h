/* viaprobe_sig.h: read-only Apple II slot-signature classification for
 * apps/maux/viaprobe.c. Pure (no maux/stdio deps) so a native gcc host test
 * can exercise it (tests/test_viaprobe_sig.c).
 *
 * The bytes are the standard $Cn00-$Cn0C slot-ROM signature read without any
 * write; a VIA/Mockingboard presents no such ROM and classifies as UNKNOWN. */
#ifndef VIAPROBE_SIG_H
#define VIAPROBE_SIG_H

enum {
    VP_CARD_UNKNOWN = 0,
    VP_CARD_SSC = 1,        /* Super Serial Card (6551) */
    VP_CARD_BLOCK = 2       /* Disk II / SmartPort / ProDOS block device */
};

static int vp_classify_sig(unsigned char s01, unsigned char s03, unsigned char s05,
                           unsigned char s07, unsigned char s0b, unsigned char s0c)
{
    if (s05 == 0x38 && s07 == 0x18 && s0b == 0x01 && s0c == 0x31)
        return VP_CARD_SSC;
    if (s01 == 0x20 && s03 == 0x00 && s05 == 0x03)
        return VP_CARD_BLOCK;
    return VP_CARD_UNKNOWN;
}

#endif
