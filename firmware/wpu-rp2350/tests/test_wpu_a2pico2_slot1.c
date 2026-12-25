/* test_wpu_a2pico2_slot1.c - A2-3598 standard A2Pico2 Slot-1 target.
 *
 * HOST tests for the portable layer of the Slot-1 WPU target:
 *   - verified standard-A2Pico2 pinout constants (MIT a2pico @3dde515)
 *     and their mapping into the shared 15-signal BSP pin map;
 *   - DEVSEL-only window qualification: IOSEL and IOSTROBE cycles,
 *     inactive ENBL, other slots, and all writes never drive D0..D7;
 *   - GPIO_RESET fall releases the bus (SMs off, D0..D7 high-Z) and
 *     rise re-arms without driving;
 *   - Lite/RP2350A variants rejected by the variant gate;
 *   - Slot 1 board descriptor: validates, CAPS slot byte 1, claims no
 *     ROM shadow / SmartPort (non-booting), never claims PINMAP_PROBED
 *     while UNPROBED; shipped Slot 5 descriptor untouched.
 *
 * The PIO programs themselves are vendored upstream MIT code
 * (pico/vendor/a2pico/a2pico2.pio, A2-3659); what is proven here is the
 * portable qualification logic they call.
 */
#include "wpu_a2pico2_slot1.h"
#include "wpu_gpio_safe.h"

#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            failures++;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

static void test_pinout_constants(void)
{
    const wpu_a2pico2_pinout_t *p = wpu_a2pico2_pinout();

    CHECK(p != NULL);
    CHECK(p->irq == 0u);
    CHECK(p->phi0 == 1u);
    CHECK(p->addr_base == 2u && p->addr_count == 12u); /* A0..A11: 2..13 */
    CHECK(p->addr_base + p->addr_count - 1u == 13u);
    CHECK(p->data_base == 14u && p->data_count == 8u); /* D0..D7: 14..21 */
    CHECK(p->data_base + p->data_count - 1u == 21u);
    CHECK(p->rw == 22u);
    CHECK(p->enbl == 26u);
    CHECK(p->reset == 27u);
    /* Distinct non-select GPIOs; selects share the one ENBL pin. */
    CHECK(p->irq != p->phi0 && p->phi0 != p->rw && p->rw != p->reset);
    CHECK(p->enbl != p->reset && p->enbl != p->irq);
    CHECK(WPU_A2P2_SLOT1_BASE == 0xC090u);
    CHECK(WPU_A2P2_SLOT1_BASE + WPU_A2P2_WINDOW_LEN - 1u == 0xC09Fu);
    /* Slot 1 base derives from the shared $C080 + (slot<<4) rule. */
    CHECK(0xC080u + (1u << 4) == WPU_A2P2_SLOT1_BASE);
}

static void test_board_descriptor(void)
{
    const wpu_board_t *b = wpu_board_a2pico2_slot1();
    const wpu_board_t *ship = wpu_board_a2pico2();
    const wpu_a2pico2_pinout_t *p = wpu_a2pico2_pinout();
    uint8_t caps[WPU_CAPS_PAYLOAD_LEN];
    uint8_t flags = 0xFFu;
    unsigned i;

    CHECK(b != NULL && ship != NULL);
    CHECK(b->board_id == WPU_BOARD_A2PICO2_SLOT1);
    CHECK(b->slot == 1u);
    CHECK(wpu_board_validate(b, NULL, 0u) == 0);
    CHECK(wpu_board_find(WPU_BOARD_A2PICO2_SLOT1) == b);
    /* Non-booting by construction: no ROM shadow, no SmartPort. */
    CHECK((b->caps & WPU_CAP_SLOT_ROM_SHADOW) == 0u);
    CHECK((b->caps & WPU_CAP_SMARTPORT) == 0u);
    CHECK((b->caps & (WPU_CAP_PING | WPU_CAP_CAPS)) ==
          (WPU_CAP_PING | WPU_CAP_CAPS));
    CHECK((b->recovery & WPU_REC_UF2) != 0u);
    CHECK((b->recovery & WPU_REC_BOOTSEL) != 0u);
    CHECK(b->clock_khz == 200000u);

    /* Pin map: upstream numbers, selects shared on ENBL, still UNPROBED. */
    CHECK((b->pins->flags & WPU_PINMAP_FLAG_UNPROBED) != 0u);
    CHECK((b->pins->flags & WPU_PINMAP_FLAG_CONTINUITY_VERIFIED) == 0u);
    CHECK(b->pins->gpio[WPU_SIG_PHI0] == p->phi0);
    CHECK(b->pins->gpio[WPU_SIG_RW] == p->rw);
    CHECK(b->pins->gpio[WPU_SIG_RES] == p->reset);
    CHECK(b->pins->gpio[WPU_SIG_IRQ] == p->irq);
    CHECK(b->pins->gpio[WPU_SIG_DEVSEL] == p->enbl);
    CHECK(b->pins->gpio[WPU_SIG_IOSEL] == p->enbl);
    CHECK(b->pins->gpio[WPU_SIG_IOSTROBE] == p->enbl);
    for (i = 0; i < WPU_A2P2_DATA_COUNT; i++)
        CHECK(b->pins->gpio[WPU_SIG_D0 + i] == p->data_base + i);

    /* CAPS: slot byte 1, reversible, never PINMAP_PROBED while unprobed. */
    CHECK(wpu_caps_encode(b, caps, &flags) == (uint16_t)WPU_CAPS_PAYLOAD_LEN);
    CHECK(caps[WPU_CAPS_OFF_SLOT] == 1u);
    CHECK((flags & WPU_CAPS_FLAG_PINMAP_PROBED) == 0u);
    CHECK((flags & WPU_CAPS_FLAG_REVERSIBLE_BOOT) != 0u);

    /* Shipped Slot 5 bench descriptor untouched. */
    CHECK(ship->slot == 5u);
    CHECK(ship->pins->gpio[WPU_SIG_PHI0] == 0u);
    CHECK((ship->pins->flags & WPU_PINMAP_FLAG_UNPROBED) != 0u);
}

static void test_window_decode(void)
{
    uint16_t a;

    /* DEVSEL: every Slot 1 window offset, ENBL active. */
    for (a = 0x090u; a <= 0x09Fu; a++) {
        CHECK(wpu_a2pico2_slot1_window(a, 1) == WPU_A2P2_WIN_DEVSEL);
        CHECK(wpu_a2pico2_slot1_should_drive(WPU_A2P2_WIN_DEVSEL, 1) == 1);
        CHECK(wpu_a2pico2_slot1_should_drive(WPU_A2P2_WIN_DEVSEL, 0) == 0);
    }
    /* IOSEL page $C100-$C1FF: classified, never drives (read or write). */
    for (a = 0x100u; a <= 0x1FFu; a++) {
        wpu_a2pico2_window_t w = wpu_a2pico2_slot1_window(a, 1);
        CHECK(w == WPU_A2P2_WIN_IOSEL);
        CHECK(!wpu_a2pico2_slot1_should_drive(w, 1));
        CHECK(!wpu_a2pico2_slot1_should_drive(w, 0));
    }
    /* IOSTROBE/ROM window $C800-$CFFF and neighbours: never drives. */
    for (a = 0x800u; a <= 0xFFFu; a += 0x37u) {
        wpu_a2pico2_window_t w = wpu_a2pico2_slot1_window(a, 1);
        CHECK(w == WPU_A2P2_WIN_IOSTROBE);
        CHECK(!wpu_a2pico2_slot1_should_drive(w, 1));
    }
    CHECK(wpu_a2pico2_slot1_window(0x800u, 1) == WPU_A2P2_WIN_IOSTROBE);
    CHECK(wpu_a2pico2_slot1_window(0xFFFu, 1) == WPU_A2P2_WIN_IOSTROBE);
    CHECK(wpu_a2pico2_slot1_window(0xC00u, 1) == WPU_A2P2_WIN_IOSTROBE);

    /* Other slots' DEVSEL windows and softswitch space: NONE. */
    CHECK(wpu_a2pico2_slot1_window(0x0D0u, 1) == WPU_A2P2_WIN_NONE); /* slot5 */
    CHECK(wpu_a2pico2_slot1_window(0x0F0u, 1) == WPU_A2P2_WIN_NONE); /* slot7 */
    CHECK(wpu_a2pico2_slot1_window(0x080u, 1) == WPU_A2P2_WIN_NONE);
    CHECK(wpu_a2pico2_slot1_window(0x0A0u, 1) == WPU_A2P2_WIN_NONE);
    CHECK(wpu_a2pico2_slot1_window(0x200u, 1) == WPU_A2P2_WIN_NONE);

    /* ENBL inactive: nothing is selected, nothing drives, any address. */
    for (a = 0x000u; a <= 0xFFFu; a += 0x5Au) {
        wpu_a2pico2_window_t w = wpu_a2pico2_slot1_window(a, 0);
        CHECK(w == WPU_A2P2_WIN_NONE);
        CHECK(!wpu_a2pico2_slot1_should_drive(w, 1));
    }
    /* Address masking: stray high bits cannot forge a DEVSEL hit. */
    CHECK(wpu_a2pico2_slot1_window(0xF090u, 1) == WPU_A2P2_WIN_DEVSEL);
    CHECK(wpu_a2pico2_slot1_should_drive(WPU_A2P2_WIN_NONE, 1) == 0);
}

static void test_reset_release(void)
{
    wpu_a2pico2_bus_state_t s;

    memset(&s, 0, sizeof s);
    /* Boot state: input-only until armed. */
    CHECK(s.sm_enabled == 0u && s.data_driving == 0u &&
          s.data_pindirs_out == 0u);

    /* Rise (reset asserted->released): re-arm SMs, still not driving. */
    wpu_a2pico2_bus_reset_rise(&s);
    CHECK(s.sm_enabled == 1u && s.data_driving == 0u &&
          s.data_pindirs_out == 0u);

    /* Mid DEVSEL read: driving. Fall must release unconditionally. */
    s.data_driving = 1u;
    s.data_pindirs_out = 0xFFu;
    wpu_a2pico2_bus_reset_fall(&s);
    CHECK(s.sm_enabled == 0u && s.data_driving == 0u &&
          s.data_pindirs_out == 0u);

    /* Fall again (idempotent) and NULL safety. */
    wpu_a2pico2_bus_reset_fall(&s);
    CHECK(s.sm_enabled == 0u && s.data_driving == 0u);
    wpu_a2pico2_bus_reset_fall(NULL);
    wpu_a2pico2_bus_reset_rise(NULL);
    CHECK(1); /* survived NULL calls */
}

static void test_variant_gate(void)
{
    CHECK(!wpu_a2pico2_is_lite_package(0u));       /* QFN-80 standard */
    CHECK(wpu_a2pico2_is_lite_package(1u));        /* QFN-60 Lite */
    CHECK(wpu_a2pico2_is_lite_package(0xFFFFFFFEu) == 0);
    CHECK(wpu_a2pico2_is_lite_package(0xFFFFFFFFu) == 1);

    /* Standard RP2350B supported; Lite package or RP2350A rejected. */
    CHECK(wpu_a2pico2_slot1_supported(0u, 0) == 1);
    CHECK(wpu_a2pico2_slot1_supported(1u, 0) == 0);
    CHECK(wpu_a2pico2_slot1_supported(0u, 1) == 0);
    CHECK(wpu_a2pico2_slot1_supported(1u, 1) == 0);
}

/* Minimal counting fake for the bus-safe pre-check on this descriptor. */
typedef struct {
    int highz, drive, lock;
} count_fake_t;
static int cf_highz(void *ctx, uint8_t g) { (void)g; ((count_fake_t *)ctx)->highz++; return 0; }
static int cf_drive(void *ctx, uint8_t g, int l) { (void)g; (void)l; ((count_fake_t *)ctx)->drive++; return 0; }
static int cf_lock(void *ctx) { ((count_fake_t *)ctx)->lock++; return 0; }

static void test_bus_safe_stays_silent_until_continuity(void)
{
    /* The Slot 1 BSP descriptor is UNPROBED (metered continuity on the
     * physical spare pending), so the shared bus-safe startup must take
     * the silent path: no pad touched, no drive, no lock. The PIO
     * wrapper's own reset model is covered by test_reset_release(). */
    count_fake_t f = {0, 0, 0};
    const wpu_gpio_ops_t ops = {cf_highz, cf_drive, cf_lock};
    wpu_bus_safe_t s;

    CHECK(wpu_bus_safe_start(&s, wpu_board_a2pico2_slot1(), &ops, &f) ==
          WPU_BUS_SAFE_UNPROBED);
    CHECK(wpu_bus_safe_locked(&s) == 0);
    CHECK(f.highz == 0 && f.drive == 0 && f.lock == 0);
    wpu_bus_safe_abort(&s);
    CHECK(f.drive == 0);
}

/* Build a latched FIFO word the way `in pins, 21` leaves it:
 * A0..A11 in bits 0..11, D0..D7 in bits 12..19, R/W in bit 20 --
 * each field assembled pin-by-pin from the GPIO map, so a bit-order
 * regression in the decoder fails here (A2-3603 PIO-01). */
static uint32_t build_latched_word(uint16_t addr12, uint8_t data, int rw)
{
    uint32_t v = 0;
    unsigned i;
    const wpu_a2pico2_pinout_t *p = wpu_a2pico2_pinout();

    CHECK(p->addr_base == 2u && p->data_base == 14u && p->rw == 22u);
    for (i = 0; i < 12u; i++)
        if ((addr12 >> i) & 1u)
            v |= 1u << i; /* A_i sampled from GPIO_ADDR+i lands at bit i */
    for (i = 0; i < 8u; i++)
        if ((data >> i) & 1u)
            v |= 1u << (12u + i);
    if (rw)
        v |= WPU_A2P2_RW_BIT;
    return v;
}

static void test_fifo_decode(void)
{
    wpu_a2pico2_latched_t t;
    uint32_t a;
    unsigned d;

    CHECK(WPU_A2P2_RW_BIT == 0x100000u); /* upstream RP2350 RW_BIT */

    /* Spot: Slot-1 DEVSEL read of $C090 with bus data 0xA5 present. */
    t = wpu_a2pico2_decode_latched(build_latched_word(0x090u, 0xA5u, 1));
    CHECK(t.addr12 == 0x090u && t.data == 0xA5u && t.rw_read == 1);
    CHECK(wpu_a2pico2_slot1_window(t.addr12, 1) == WPU_A2P2_WIN_DEVSEL);
    CHECK(wpu_a2pico2_slot1_should_drive(WPU_A2P2_WIN_DEVSEL, t.rw_read));

    /* Spot: $CFFF write, data 0x00. */
    t = wpu_a2pico2_decode_latched(build_latched_word(0xFFFu, 0x00u, 0));
    CHECK(t.addr12 == 0xFFFu && t.data == 0x00u && t.rw_read == 0);
    CHECK(wpu_a2pico2_slot1_window(t.addr12, 1) == WPU_A2P2_WIN_IOSTROBE);

    /* Exhaustive address sweep for representative data/RW combos. */
    for (d = 0; d <= 0xFFu; d += 0x3Du) {
        for (a = 0; a <= 0xFFFu; a++) {
            wpu_a2pico2_latched_t x = wpu_a2pico2_decode_latched(
                build_latched_word((uint16_t)a, (uint8_t)d, (int)(a & 1u)));
            CHECK(x.addr12 == (uint16_t)a);
            CHECK(x.data == (uint8_t)d);
            CHECK(x.rw_read == (int)(a & 1u));
        }
    }

    /* High FIFO bits above 20 never invent an address or R/W. */
    t = wpu_a2pico2_decode_latched(0xFFF00090u | 0xA5000u);
    CHECK(t.addr12 == 0x090u);
    CHECK(t.data == 0xA5u);
    CHECK(t.rw_read == 1);
}

int main(void)
{
    test_fifo_decode();
    test_pinout_constants();
    test_board_descriptor();
    test_window_decode();
    test_reset_release();
    test_variant_gate();
    test_bus_safe_stays_silent_until_continuity();
    printf("test_wpu_a2pico2_slot1: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
