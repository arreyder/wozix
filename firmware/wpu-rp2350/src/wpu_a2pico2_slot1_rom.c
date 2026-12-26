/* wpu_a2pico2_slot1_rom.c - bounded Slot-1 executable IOSEL ROM template.
 *
 * See include/wpu_a2pico2_slot1_rom.h for the bus and snapshot contract.
 * This is a host-testable portable module; it has no Pico SDK dependency.
 */
#include "wpu_a2pico2_slot1_rom.h"

static const uint8_t wpu_s1rom_fixed[WPU_S1ROM_TEMPLATE_LEN] = {
    0xA9u, WPU_S1ROM_FIXED_A,
    0xA2u, WPU_S1ROM_FIXED_X,
    0xA0u, WPU_S1ROM_FIXED_Y,
    0x60u
};

static void wpu_s1rom_copy(uint8_t dst[WPU_S1ROM_TEMPLATE_LEN],
                           const uint8_t src[WPU_S1ROM_TEMPLATE_LEN])
{
    unsigned i;

    for (i = 0u; i < WPU_S1ROM_TEMPLATE_LEN; i++)
        dst[i] = src[i];
}

static void wpu_s1rom_store_fixed_snapshot(wpu_s1rom_snapshot_t *s,
                                           uint32_t generation)
{
    wpu_s1rom_copy(s->bytes, wpu_s1rom_fixed);
    s->generation = generation;
    s->valid = 1u;
}

int wpu_a2pico2_slot1_rom_validate_template(const uint8_t *bytes, size_t len)
{
    if (bytes == NULL || len != WPU_S1ROM_TEMPLATE_LEN)
        return 0;
    /* Exact LDA #imm / LDX #imm / LDY #imm / RTS shape only.  The
     * immediate bytes (1, 3, 5) are data, never opcodes. */
    if (bytes[0] != 0xA9u || bytes[2] != 0xA2u ||
        bytes[4] != 0xA0u || bytes[6] != 0x60u)
        return 0;
    return 1;
}

void wpu_a2pico2_slot1_rom_init(wpu_a2pico2_slot1_rom_t *r)
{
    if (r == NULL)
        return;
    wpu_s1rom_store_fixed_snapshot(&r->snap[0], 1u);
    r->snap[1].generation = 0u;
    r->snap[1].valid = 0u;
    {
        unsigned i;

        for (i = 0u; i < WPU_S1ROM_TEMPLATE_LEN; i++)
            r->snap[1].bytes[i] = 0u;
    }
    r->active_idx = 0u;
    r->pending_idx = 1u;
    r->pending_valid = 0u;
    r->pinned = 0u;
    r->active_generation = 1u;
    r->next_generation = 2u;
    r->reads = 0u;
    r->enters = 0u;
    r->returns = 0u;
    r->publishes_committed = 0u;
    r->publishes_pending = 0u;
    r->rejects = 0u;
    r->resets = 0u;
}

int wpu_a2pico2_slot1_rom_publish(wpu_a2pico2_slot1_rom_t *r,
                                  const uint8_t *bytes, size_t len)
{
    uint8_t target;
    uint32_t generation;

    if (r == NULL || !wpu_a2pico2_slot1_rom_validate_template(bytes, len)) {
        if (r != NULL)
            r->rejects++;
        return 0;
    }
    generation = r->next_generation++;
    if (generation == 0u) {
        /* Keep generation non-zero across a theoretical wrap. */
        r->next_generation = 2u;
        generation = 1u;
    }
    target = (uint8_t)(1u - r->active_idx);
    if (r->pending_valid)
        target = r->pending_idx;
    wpu_s1rom_copy(r->snap[target].bytes, bytes);
    r->snap[target].generation = generation;
    r->snap[target].valid = 1u;

    if (!r->pinned) {
        /* No call in flight: complete the swap atomically at this
         * boundary.  The other bank becomes the next pending/write bank. */
        r->active_idx = target;
        r->pending_idx = (uint8_t)(1u - target);
        r->pending_valid = 0u;
        r->active_generation = generation;
        r->publishes_committed++;
    } else {
        /* Pinned through RTS: keep the active bytes immutable until the
         * last call reads the RTS opcode.  A newer publication while
         * already pending replaces the pending bank completely. */
        r->pending_idx = target;
        r->pending_valid = 1u;
        r->publishes_pending++;
    }
    return 1;
}

int wpu_a2pico2_slot1_rom_is_exec_addr(uint16_t addr12)
{
    addr12 &= 0x0FFFu;
    return addr12 >= WPU_S1ROM_ENTRY_ADDR &&
           addr12 <= WPU_S1ROM_LAST_ADDR;
}

int wpu_a2pico2_slot1_rom_should_drive_at(
    const wpu_a2pico2_slot1_rom_t *r, uint16_t addr12, int rw_read)
{
    if (r == NULL || rw_read == 0)
        return 0;
    if (!wpu_a2pico2_slot1_rom_is_exec_addr(addr12))
        return 0;
    return r->snap[r->active_idx].valid != 0u;
}

uint8_t wpu_a2pico2_slot1_rom_read(wpu_a2pico2_slot1_rom_t *r,
                                   uint16_t addr12)
{
    wpu_s1rom_snapshot_t *active;
    unsigned offset;
    uint8_t reply;

    addr12 &= 0x0FFFu;
    if (r == NULL || !wpu_a2pico2_slot1_rom_is_exec_addr(addr12))
        return 0xFFu;
    active = &r->snap[r->active_idx];
    if (!active->valid)
        return 0xFFu;
    offset = (unsigned)(addr12 - WPU_S1ROM_ENTRY_ADDR);
    reply = active->bytes[offset];
    r->reads++;

    /* Single-bit pin, not a counter: W65C02S IRQ/NMI entry dummy-reads
     * PC twice without incrementing it, so repeated $C180 reads (entry
     * plus dummy reads, or a stray data read) must be idempotent and
     * self-heal at the next $C186 read instead of leaking a depth. */
    if (offset == 0u) {
        r->pinned = 1u;
        r->enters++;
    }
    if (offset == WPU_S1ROM_RTS_OFFSET && r->pinned) {
        r->pinned = 0u;
        r->returns++;
        if (r->pending_valid) {
            /* The RTS byte above came from the old snapshot; the next
             * call enters the newly committed immutable snapshot. */
            r->active_idx = r->pending_idx;
            r->pending_idx = (uint8_t)(1u - r->active_idx);
            r->pending_valid = 0u;
            r->active_generation = r->snap[r->active_idx].generation;
            r->publishes_committed++;
        }
    }
    return reply;
}

void wpu_a2pico2_slot1_rom_reset(wpu_a2pico2_slot1_rom_t *r)
{
    uint32_t generation;

    if (r == NULL)
        return;
    if (r->next_generation < 2u)
        r->next_generation = 2u;
    generation = r->next_generation++;
    wpu_s1rom_store_fixed_snapshot(&r->snap[0], generation);
    r->snap[1].valid = 0u;
    r->snap[1].generation = 0u;
    r->active_idx = 0u;
    r->pending_idx = 1u;
    r->pending_valid = 0u;
    r->pinned = 0u;
    r->active_generation = generation;
    r->resets++;
}

uint32_t wpu_a2pico2_slot1_rom_active_generation(
    const wpu_a2pico2_slot1_rom_t *r)
{
    if (r == NULL)
        return 0u;
    return r->active_generation;
}

int wpu_a2pico2_slot1_rom_pinned(const wpu_a2pico2_slot1_rom_t *r)
{
    if (r == NULL)
        return 0;
    return r->pinned != 0u;
}

void wpu_a2pico2_slot1_rom_get_active(
    const wpu_a2pico2_slot1_rom_t *r, uint8_t out[WPU_S1ROM_TEMPLATE_LEN])
{
    unsigned i;

    if (out == NULL)
        return;
    if (r == NULL) {
        for (i = 0u; i < WPU_S1ROM_TEMPLATE_LEN; i++)
            out[i] = 0xFFu;
        return;
    }
    wpu_s1rom_copy(out, r->snap[r->active_idx].bytes);
}
