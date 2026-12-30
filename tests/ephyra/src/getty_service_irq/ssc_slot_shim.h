/* host shim for apps/maux/ssc_slot.h: only ssc_present() is used by the
 * service boot gate; the real header's ssc_write() is 6502 inline asm. */
#ifndef MAUX_SSC_SLOT_H
#define MAUX_SSC_SLOT_H
static int g_ssc2_present;
static int ssc_present(int slot) { return slot == 2 && g_ssc2_present; }
#endif
