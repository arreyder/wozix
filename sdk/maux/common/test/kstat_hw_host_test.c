/* Host unit tests for the SYS_KSTAT op-3 hardware capability record
 * (A2-1384 Phase B): the struct layout the kernel writes, the MAUX_CAP_*
 * bit values the kernel's KSEG routine builds, and the decoders in hwcap.c.
 * Pure C: no syscall, no card.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I sdk/maux/include \
 *       hwcap.c kstat_hw_host_test.c -o kstat_hw_host_test
 */
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <kstat.h>

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        ++fails;
    }
}

/* The 16-byte record the kernel stages in KST_OUT and copies out. These
 * offsets are the ABI: src/kernel/ksthw.s writes them and kstat.c reads them
 * through this struct. */
static void test_layout(void)
{
    check(sizeof(struct maux_kstat_hw) == 16, "the record is 16 bytes");
    check(offsetof(struct maux_kstat_hw, ver) == 0, "ver at +0");
    check(offsetof(struct maux_kstat_hw, caps) == 1, "caps at +1");
    check(offsetof(struct maux_kstat_hw, caps_hi) == 2, "caps_hi at +2");
    check(offsetof(struct maux_kstat_hw, banks) == 3, "banks at +3");
    check(offsetof(struct maux_kstat_hw, timer_mode) == 4, "timer_mode at +4");
    check(offsetof(struct maux_kstat_hw, drivers) == 5, "drivers at +5");
    check(offsetof(struct maux_kstat_hw, slots) == 8, "slots at +8");
    check(MAUX_HW_SLOTS == 8, "eight slots, one byte each");
    check(MAUX_HW_VER == 1, "record version 1");
}

/* The kernel patch builds the same bits; a change on either side without the
 * other is what this catches. */
static void test_cap_bits(void)
{
    check(MAUX_CAP_SERIAL == 0x01, "CAP_SERIAL is bit 0");
    check(MAUX_CAP_MB == 0x02, "CAP_MB is bit 1");
    check(MAUX_CAP_RAMWORKS == 0x04, "CAP_RAMWORKS is bit 2");
    check(MAUX_CAP_COGS == 0x08, "CAP_COGS is bit 3");
    check(MAUX_CAP_W5100 == 0x10, "CAP_W5100 is bit 4");
    check(MAUX_CAP_NSC == 0x20, "CAP_NSC is bit 5");
    check(MAUX_HW_SLOT_NONE == 0 && MAUX_HW_SLOT_COGS == 1 &&
              MAUX_HW_SLOT_W5100 == 2 && MAUX_HW_SLOT_NSC == 3,
          "slot classes 0..3");
}

static void test_decode(void)
{
    struct maux_kstat_hw hw;

    memset(&hw, 0, sizeof hw);
    hw.ver = MAUX_HW_VER;
    hw.caps = MAUX_CAP_SERIAL | MAUX_CAP_COGS | MAUX_CAP_RAMWORKS;
    hw.banks = 64;
    hw.timer_mode = 3;
    hw.drivers = 2;
    hw.slots[6] = MAUX_HW_SLOT_COGS;
    hw.slots[3] = MAUX_HW_SLOT_W5100;

    check(maux_hw_has(&hw, MAUX_CAP_COGS) == 1, "COGS is advertised");
    check(maux_hw_has(&hw, MAUX_CAP_W5100) == 0, "W5100 is not");
    check(maux_hw_has(&hw, MAUX_CAP_MB) == 0, "Mockingboard is not the clock source");
    check(maux_hw_slot_of(&hw, MAUX_HW_SLOT_COGS) == 6, "the CoGS is in slot 6");
    check(maux_hw_slot_of(&hw, MAUX_HW_SLOT_W5100) == 3, "the W5100 is in slot 3");
    check(maux_hw_slot_of(&hw, MAUX_HW_SLOT_NSC) == -1, "no NSC published a slot");
    check(!strcmp(maux_hw_slot_name(MAUX_HW_SLOT_COGS), "cogs"), "slot name cogs");
    check(!strcmp(maux_hw_slot_name(MAUX_HW_SLOT_W5100), "w5100"), "slot name w5100");
    check(!strcmp(maux_hw_slot_name(MAUX_HW_SLOT_NSC), "nsc"), "slot name nsc");
    check(!strcmp(maux_hw_slot_name(MAUX_HW_SLOT_NONE), "-"), "no-slot name -");
    check(!strcmp(maux_hw_slot_name(9), "-"), "an unknown class is -");

    /* A machine with no coprocessors at all: every question answers "absent"
     * rather than blocking, which is the documented 65C02 fallback. */
    memset(&hw, 0, sizeof hw);
    hw.ver = MAUX_HW_VER;
    check(maux_hw_has(&hw, MAUX_CAP_COGS) == 0 &&
              maux_hw_slot_of(&hw, MAUX_HW_SLOT_COGS) == -1,
          "a bare //e reports no CoGS and no slot");
}

int main(void)
{
    test_layout();
    test_cap_bits();
    test_decode();
    printf("kstat_hw: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
