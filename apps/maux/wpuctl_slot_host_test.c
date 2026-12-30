/* wpuctl_slot_host_test.c — A2-1824 (GH16): slot I/O address math and
 * mapped-MMIO softswitch trap for the /bin/wpuctl guest transport.
 *
 * Compiles the REAL apps/maux/wpuctl.c (main renamed) against a 256-byte
 * model of the $C000-$C0FF I/O page:
 *
 *   $C000-$C08F  motherboard softswitches / slot 0: any access is a
 *                FAILURE (recorded in soft_hits); reads float 0xFF.
 *   $C090-$C0FF  slot 1..7 windows; slot 5 ($C0D0) carries a framed
 *                WPU stub (ID0='W', ID1='P', ABI 0x0001, TX capture,
 *                RX/TXFREE).  Other windows read 0xFF (empty bus).
 *
 * Build (also run by scripts/test-wpuctl-host.sh, plain + ASan/UBSan):
 *   cc -std=c11 -O2 -Wall -Wextra -Werror -Iapps/maux \
 *      apps/maux/wpuctl_slot_host_test.c -o /tmp/wpuctl_slot_test
 */
#define WCTL_SLOT_HOST_TEST 1

#include <stdio.h>
#include <string.h>

#include "wpuctl_slot.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) {
        ++fails;
        printf("FAIL: %s\n", what);
    }
}

/* --- $C000-$C0FF mapped I/O page -------------------------------------- */

#define SOFT_BASE 0xC000u
#define SOFT_END  0xC08Fu

static uint8_t page[256];
static unsigned soft_hits;
static uint16_t soft_last;
static unsigned tx_len;
static uint8_t tx_bytes[16];
static uint8_t rx_byte;
static unsigned rx_len;

uint8_t wctl_test_io_read(uint16_t addr)
{
    unsigned off = (unsigned)(addr - SOFT_BASE);
    if (addr >= SOFT_BASE && addr <= SOFT_END) {
        ++soft_hits;
        soft_last = addr;
        return 0xFFu;
    }
    if (addr == 0xC0D8u)                 /* slot 5 RXCNT */
        return (uint8_t)rx_len;
    if (addr == 0xC0D7u) {               /* slot 5 RX pop */
        if (rx_len == 0u)
            return 0xFFu;
        rx_len = 0u;
        return rx_byte;
    }
    return page[off];
}

void wctl_test_io_write(uint16_t addr, uint8_t val)
{
    unsigned off = (unsigned)(addr - SOFT_BASE);
    if (addr >= SOFT_BASE && addr <= SOFT_END) {
        ++soft_hits;
        soft_last = addr;
        return;
    }
    if (addr == 0xC0D6u) {               /* slot 5 TX push */
        if (tx_len < sizeof tx_bytes)
            tx_bytes[tx_len++] = val;
        return;
    }
    page[off] = val;
}

/* --- the real guest transport (main is never called) ------------------ */
#define main wpuctl_main_never_called
#include "wpuctl.c"
#undef main

static void setup_page(void)
{
    memset(page, 0xFF, sizeof page);     /* empty bus floats high */
    memset(tx_bytes, 0, sizeof tx_bytes);
    soft_hits = 0;
    soft_last = 0;
    tx_len = 0;
    rx_len = 1;
    rx_byte = 0x3Cu;
    page[0xD0] = 0x57;                   /* ID0 'W' */
    page[0xD1] = 0x50;                   /* ID1 'P' */
    page[0xD2] = 0x01;                   /* ABI 0x0001 */
    page[0xD3] = 0x00;
    page[0xD4] = 0x00;                   /* STATUS */
    page[0xD9] = 0xFF;                   /* TXFREE */
}

static void test_slot_table(void)
{
    unsigned slot, reg;
    for (slot = 1u; slot <= 7u; ++slot) {
        for (reg = 0u; reg < 16u; ++reg) {
            uint16_t addr = 0;
            uint16_t want = (uint16_t)(0xC080u + (slot << 4) + reg);
            check(wctl_slot_reg_addr(slot, reg, &addr) == 0 &&
                  addr == want, "slot/reg address");
            check(!wctl_addr_is_softswitch(addr), "card address not softswitch");
            check(addr >= 0xC090u && addr <= 0xC0FFu, "card address in slot page");
        }
    }
    /* Concrete GH16 anchors. */
    {
        uint16_t a = 0;
        check(wctl_slot_reg_addr(5, 0, &a) == 0 && a == 0xC0D0u, "slot 5 base $C0D0");
        check(wctl_slot_reg_addr(6, 0, &a) == 0 && a == 0xC0E0u, "slot 6 base $C0E0");
        check(wctl_slot_reg_addr(7, 0, &a) == 0 && a == 0xC0F0u, "slot 7 base $C0F0");
        check(wctl_slot_reg_addr(5, 0x0F, &a) == 0 && a == 0xC0DFu, "slot 5 reg 15");
        check(wctl_slot_reg_addr(4, 0x0A, &a) == 0 && a == 0xC0CAu, "slot 4 reg 10");
    }
    /* The historical formula ($C000 + slot<<4) must be pinned as a
     * softswitch write. */
    check(wctl_addr_is_softswitch(0xC000u + (5u << 4)), "$C050 is a softswitch");
    check(wctl_addr_is_softswitch(0xC000u + (6u << 4)), "$C060 is a softswitch");
    check(wctl_addr_is_softswitch(0xC000u + (7u << 4)), "$C070 is a softswitch");
    check(!wctl_addr_is_softswitch(0xC090u) && !wctl_addr_is_softswitch(0xC0FFu),
          "slot page itself is not a softswitch");
}

static void test_reject_invalid(void)
{
    uint16_t addr = 0xBEEFu;             /* sentinel: must stay untouched */
    check(wctl_slot_reg_addr(0, 0, &addr) == -1 && addr == 0xBEEFu, "slot 0 rejected");
    check(wctl_slot_reg_addr(8, 0, &addr) == -1 && addr == 0xBEEFu, "slot 8 rejected");
    check(wctl_slot_reg_addr(255, 0, &addr) == -1, "slot 255 rejected");
    check(wctl_slot_reg_addr(0x1000, 0, &addr) == -1, "huge slot rejected");
    check(wctl_slot_reg_addr(1, 16, &addr) == -1 && addr == 0xBEEFu, "reg 16 rejected");
    check(wctl_slot_reg_addr(7, 0x80, &addr) == -1, "huge reg rejected");
}

static void test_softswitch_fake_traps(void)
{
    uint16_t a = 0;
    setup_page();
    /* The fake itself must record any access to $C000-$C08F. */
    (void)wctl_test_io_read(0xC050u);
    check(soft_hits == 1 && soft_last == 0xC050u, "fake traps reads");
    wctl_test_io_write(0xC051u, 0x00);
    check(soft_hits == 2 && soft_last == 0xC051u, "fake traps writes");
    /* A card access at $C0D0 must not touch the trap region. */
    (void)wctl_test_io_read(0xC0D0u);
    check(soft_hits == 2, "card window is not trapped");
    /* And the validated helper can never yield a trapped address. */
    for (unsigned slot = 1u; slot <= 7u; ++slot)
        for (unsigned reg = 0u; reg < 16u; ++reg) {
            check(wctl_slot_reg_addr(slot, reg, &a) == 0, "helper ok");
            check(!wctl_addr_is_softswitch(a), "helper never yields softswitch");
        }
}

static void test_transport_mapped(void)
{
    guest_ctx_t g;
    uint8_t byte = 0;

    setup_page();
    g.slot = 5u;

    check(slot_present(1u) == 0, "slot 1 empty");
    check(slot_present(4u) == 0, "slot 4 empty");
    check(slot_present(5u) == 1, "slot 5 framed stub present");
    check(slot_present(6u) == 0, "slot 6 empty");
    check(slot_present(7u) == 0, "slot 7 empty");

    check(guest_put(&g, 0xA5u) == 0, "guest_put succeeds");
    check(tx_len == 1u && tx_bytes[0] == 0xA5u, "TX byte reaches slot 5 window");
    check(guest_put(&g, 0x5Au) == 0, "guest_put second byte");
    check(tx_len == 2u && tx_bytes[1] == 0x5Au, "second TX byte");

    check(guest_get(&g, &byte) == 1 && byte == 0x3Cu, "guest_get pops RX");
    check(guest_get(&g, &byte) == 0, "RX queue empty");
    check(soft_hits == 0, "transport never touched $C000-$C08F");

    /* The historical $C000+(slot<<4) transport would have written the
     * GRAPHICS softswitch here: prove the fake catches it (this is the
     * regression value of the mapped fake). */
    wctl_test_io_write((uint16_t)(0xC000u + (5u << 4)), 0x00);
    check(soft_hits == 1 && soft_last == 0xC050u, "old base trips the trap");
}

int main(void)
{
    setup_page();
    test_slot_table();
    test_reject_invalid();
    test_softswitch_fake_traps();
    test_transport_mapped();
    printf("wpuctl_slot_host_test: %d checks, %d fails\n", checks, fails);
    return fails != 0;
}
