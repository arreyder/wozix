/*
 * test_open_cogs_proto.c - host unit tests for the Open CoGS Slice 1A
 * clean-room core. Exercises the pin-map contract, register/FIFO
 * behavior, capability discovery, bounded framing, malformed-input
 * rejection, mid-transfer cancel/reset recovery, ring backpressure,
 * bus-phase OE discipline, and the static RAM budget.
 */
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "cogs_bus_model.h"
#include "cogs_pinmap.h"
#include "cogs_proto.h"
#include "cogs_w5500.h"

static int checks_run;
static int checks_failed;

#define CHECK(cond)                                                     \
    do {                                                                \
        checks_run++;                                                   \
        if (!(cond)) {                                                  \
            checks_failed++;                                            \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
        }                                                               \
    } while (0)

/* Pop n bytes from the h2c ring into out[]; returns count popped. */
static uint32_t drain_h2c(cogs_dev_t *dev, uint8_t *out, uint32_t max)
{
    uint32_t n = 0;
    while (n < max && cogs_ring_pop(&dev->h2c, &out[n]) == COGS_OK) {
        n++;
    }
    return n;
}

static void test_pinmap_contract(void)
{
    /* Runtime mirrors of the compile-time _Static_assert proof. */
    CHECK((COGS_BUS_GPIO_MASK & COGS_SPI_GPIO_MASK) == 0);
    CHECK((COGS_BUS_GPIO_MASK & COGS_RADIO_GPIO_MASK) == 0);
    CHECK((COGS_SPI_GPIO_MASK & COGS_RADIO_GPIO_MASK) == 0);
    CHECK(COGS_ALL_MAPPED_MASK == ((1u << 30) - 1u));
    CHECK(COGS_GPIO_COUNT == 30u);
    CHECK(COGS_GPIO_ENBL == 2u);
    CHECK(COGS_ADDR_FIRST_GPIO == 3u && COGS_ADDR_COUNT == 12u);
    CHECK(COGS_GPIO_RW == 15u);
    /* The one legal alias: D0-D7 pins are exactly A0-A7 pins. */
    CHECK(COGS_DATA_FIRST_GPIO == COGS_ADDR_FIRST_GPIO);
    CHECK(COGS_DATA_COUNT == 8u);
    CHECK(COGS_GPIO_PHI1 == 16u && COGS_GPIO_RESET == 17u);
    CHECK(COGS_GPIO_IRQ == 18u);
    CHECK(COGS_GPIO_ADDR_OE == 26u && COGS_GPIO_DATA_OE == 27u);
    CHECK(COGS_GPIO_DATA_DIR == 28u);
    CHECK(COGS_GPIO_W5500_CS == 0u && COGS_GPIO_W5500_SCK == 22u);
    /* OE/DIR polarities stay flagged UNPROBED until DMM continuity. */
    CHECK((COGS_PIN_ADDR_OE_FLAGS & COGS_PIN_FLAG_UNPROBED) != 0);
    CHECK((COGS_PIN_DATA_OE_FLAGS & COGS_PIN_FLAG_UNPROBED) != 0);
    CHECK((COGS_PIN_DATA_DIR_FLAGS & COGS_PIN_FLAG_UNPROBED) != 0);
    CHECK(COGS_PINMAP_STATE == COGS_PINMAP_UNPROBED);
    /* Phase timing budget at 150 MHz. */
    CHECK(cogs_cycles_for_ns(COGS_BUS_PHASE_NS, COGS_PIO_CLOCK_HZ) ==
          COGS_PHASE_CYCLES_150MHZ);
    CHECK(COGS_PHASE_CYCLES_150MHZ == 73u);
    CHECK(cogs_cycles_for_ns(COGS_BUS_READ_DEADLINE_NS,
                             COGS_PIO_CLOCK_HZ) == 75u);
}

static void test_ring_basics(void)
{
    static uint8_t storage[8];
    cogs_ring_t ring;
    uint8_t byte = 0;
    cogs_ring_init(&ring, storage, sizeof(storage));
    CHECK(cogs_ring_is_empty(&ring));
    CHECK(cogs_ring_pop(&ring, &byte) == COGS_ERR_EMPTY);
    CHECK(cogs_ring_push(&ring, 0x41) == COGS_OK);
    CHECK(cogs_ring_push(&ring, 0x42) == COGS_OK);
    CHECK(cogs_ring_count(&ring) == 2u);
    CHECK(cogs_ring_peek(&ring, &byte) == COGS_OK && byte == 0x41);
    CHECK(cogs_ring_pop(&ring, &byte) == COGS_OK && byte == 0x41);
    /* Wrap-around across the storage end. */
    for (uint32_t i = 0; i < 7u; i++) {
        CHECK(cogs_ring_push(&ring, (uint8_t)i) == COGS_OK);
    }
    CHECK(cogs_ring_is_full(&ring));
    CHECK(cogs_ring_push(&ring, 0xFF) == COGS_ERR_FULL); /* backpressure */
    CHECK(cogs_ring_pop(&ring, &byte) == COGS_OK && byte == 0x42);
    cogs_ring_flush(&ring);
    CHECK(cogs_ring_is_empty(&ring));
}

static void test_register_contract(void)
{
    static cogs_dev_t dev;
    cogs_dev_init(&dev);
    /* Presence/discovery: read-only, steady, Open-class VERSION. */
    CHECK(cogs_reg_read(&dev, COGS_REG_ID) == 0xA2u);
    CHECK(cogs_reg_read(&dev, COGS_REG_VERSION) == COGS_OPEN_VERSION);
    CHECK(cogs_version_is_steady(COGS_OPEN_VERSION));
    CHECK(cogs_version_is_open(COGS_OPEN_VERSION));
    CHECK(!cogs_version_is_steady(0x00u));
    CHECK(!cogs_version_is_steady(0xFFu));
    CHECK(!cogs_version_is_steady(0xA2u));
    CHECK(!cogs_version_is_open(0x04u) && !cogs_version_is_open(0x05u));
    CHECK(cogs_version_is_steady(0x04u) && cogs_version_is_steady(0x05u));
    /* Writes to read-only registers are ignored. */
    CHECK(cogs_reg_write(&dev, COGS_REG_ID, 0x00) == COGS_OK);
    CHECK(cogs_reg_read(&dev, COGS_REG_ID) == 0xA2u);
    /* Empty DATA read returns $00 and STATUS shows no RX avail. */
    CHECK(cogs_reg_read(&dev, COGS_REG_DATA) == 0x00u);
    CHECK((cogs_reg_read(&dev, COGS_REG_STATUS) &
           COGS_STATUS_RX_AVAIL) == 0);
    CHECK((cogs_reg_read(&dev, COGS_REG_STATUS) &
           COGS_STATUS_TX_READY) != 0);
    /* STATUS reads are side-effect free. */
    uint8_t s1 = cogs_reg_read(&dev, COGS_REG_STATUS);
    uint8_t s2 = cogs_reg_read(&dev, COGS_REG_STATUS);
    CHECK(s1 == s2);
    CHECK((s1 & 0x27u) == 0); /* bits 5,2,1,0 read zero */
    /* DATA write pushes H2C, read pops C2H. */
    CHECK(cogs_reg_write(&dev, COGS_REG_DATA, 0x55) == COGS_OK);
    CHECK(cogs_ring_count(&dev.h2c) == 1u);
    CHECK(cogs_ring_push(&dev.c2h, 0x99) == COGS_OK);
    CHECK((cogs_reg_read(&dev, COGS_REG_STATUS) &
           COGS_STATUS_RX_AVAIL) != 0);
    CHECK(cogs_reg_read(&dev, COGS_REG_DATA) == 0x99u);
    CHECK(cogs_reg_read(&dev, COGS_REG_DATA) == 0x00u);
    /* CDA/VOLIO parity storage. */
    CHECK(cogs_reg_write(&dev, COGS_REG_CDA, 0xA5) == COGS_OK);
    CHECK(cogs_reg_read(&dev, COGS_REG_CDA) == 0xA5u);
    CHECK(cogs_reg_write(&dev, COGS_REG_VOLIO, 7) == COGS_OK);
    CHECK(cogs_reg_read(&dev, COGS_REG_VOLIO) == 7u);
    /* USTAT handle validity bit. */
    CHECK(cogs_reg_write(&dev, COGS_REG_USTAT_H, 3) == COGS_OK);
    CHECK((cogs_reg_read(&dev, COGS_REG_USTAT_F) & 0x80u) != 0);
    /* Legacy caps honestly zero in 1A; internal caps list real feats. */
    CHECK(cogs_legacy_caps() == 0u);
    CHECK((cogs_caps() & COGS_CAP_FRAME_PARSER) != 0);
    CHECK((cogs_caps() & COGS_CAP_DISCOVERY) != 0);
}

static void test_rxhi_latch_and_bulk(void)
{
    static cogs_dev_t dev;
    cogs_dev_init(&dev);
    for (uint32_t i = 0; i < 600u; i++) {
        CHECK(cogs_ring_push(&dev.c2h, (uint8_t)i) == COGS_OK);
    }
    CHECK(cogs_reg_read(&dev, COGS_REG_BULK) == 0xFFu); /* >=512 */
    uint8_t lo = cogs_reg_read(&dev, COGS_REG_RXLO);
    CHECK(lo == (uint8_t)(600u & 0xFFu));
    CHECK(cogs_reg_read(&dev, COGS_REG_RXHI) == (uint8_t)(600u >> 8));
    /* RXLO/RXHI reads do not consume. */
    CHECK(cogs_ring_count(&dev.c2h) == 600u);
    for (uint32_t i = 0; i < 100u; i++) {
        uint8_t b = 0;
        CHECK(cogs_ring_pop(&dev.c2h, &b) == COGS_OK);
    }
    CHECK(cogs_reg_read(&dev, COGS_REG_BULK) == 0x00u);
    /* RXLO snapshot across the 0x00FF -> 0x0100 boundary: the latched
     * RXHI must always describe the same count as the returned RXLO. */
    cogs_dev_init(&dev);
    for (uint32_t i = 0; i < 255u; i++) {
        CHECK(cogs_ring_push(&dev.c2h, 0xAB) == COGS_OK);
    }
    CHECK(cogs_reg_read(&dev, COGS_REG_RXLO) == 0xFFu);
    /* Push BETWEEN RXLO and RXHI: live count becomes 256 (RXLO would
     * now read 0x00) but latched RXHI must still read 0 — this is the
     * real non-tearing latch invariant, not a quiescent re-read. */
    CHECK(cogs_ring_push(&dev.c2h, 0xAB) == COGS_OK);
    CHECK(cogs_ring_count(&dev.c2h) == 256u);
    CHECK(cogs_reg_read(&dev, COGS_REG_RXHI) == 0x00u);
    CHECK(cogs_reg_read(&dev, COGS_REG_RXLO) == 0x00u);
    CHECK(cogs_reg_read(&dev, COGS_REG_RXHI) == 0x01u);
    /* Side-set mirrors (pio/cogs_bus.pio): ADDR_OE and DATA_OE are
     * never asserted together in any drive state. */
    {
        static const uint32_t sides[] = {
            COGS_SIDE_OFF, COGS_SIDE_ADDR_ONLY, COGS_SIDE_WRITE,
            COGS_SIDE_READ_DRIVE
        };
        for (uint32_t i = 0; i < sizeof sides / sizeof sides[0]; i++) {
            CHECK((sides[i] & COGS_SIDE_ADDR_OE & COGS_SIDE_DATA_OE) == 0);
            CHECK((sides[i] & (COGS_SIDE_ADDR_OE | COGS_SIDE_DATA_OE)) !=
                  (COGS_SIDE_ADDR_OE | COGS_SIDE_DATA_OE));
        }
        CHECK(COGS_SIDE_ADDR_ONLY == 0x1u);
        CHECK(COGS_SIDE_WRITE == 0x2u);
        CHECK(COGS_SIDE_READ_DRIVE == 0x6u);
    }
}

static void test_control_pulses(void)
{
    static cogs_dev_t dev;
    cogs_dev_init(&dev);
    CHECK(cogs_reg_write(&dev, COGS_REG_DATA, 1) == COGS_OK);
    CHECK(cogs_ring_push(&dev.c2h, 2) == COGS_OK);
    uint32_t sync0 = dev.sync;
    /* Flush H2C bit: empties H2C only, resets parser, SYNC bumps. */
    CHECK(cogs_reg_write(&dev, COGS_REG_CONTROL,
                         COGS_CONTROL_FLUSH_H2C) == COGS_OK);
    CHECK(cogs_ring_is_empty(&dev.h2c));
    CHECK(cogs_ring_count(&dev.c2h) == 1u);
    CHECK(dev.sync == sync0 + 1u);
    CHECK(dev.parser.state == COGS_PARSE_OPCODE);
    /* Flush C2H bit empties card-to-host only. */
    CHECK(cogs_reg_write(&dev, COGS_REG_CONTROL,
                         COGS_CONTROL_FLUSH_C2H) == COGS_OK);
    CHECK(cogs_ring_is_empty(&dev.c2h));
    /* Soft reset: generation bumps, everything flushed. */
    CHECK(cogs_reg_write(&dev, COGS_REG_DATA, 3) == COGS_OK);
    uint32_t gen0 = dev.generation;
    CHECK(cogs_reg_write(&dev, COGS_REG_CONTROL,
                         COGS_CONTROL_SOFT_RESET) == COGS_OK);
    CHECK(dev.generation == gen0 + 1u);
    CHECK(cogs_ring_is_empty(&dev.h2c) && cogs_ring_is_empty(&dev.c2h));
    /* Reserved IRQ-enable bit is a no-op in 1A (never asserts /IRQ). */
    CHECK(cogs_reg_write(&dev, COGS_REG_CONTROL,
                         COGS_CONTROL_IRQ_ENABLE) == COGS_OK);
    CHECK(dev.generation == gen0 + 1u);
}

static void test_frame_parser(void)
{
    static cogs_dev_t dev;
    cogs_dev_init(&dev);
    /* Valid frame: op=0x10 len=3 payload "abc". */
    CHECK(cogs_proto_feed(&dev, 0x10) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0x03) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0x00) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 'a') == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 'b') == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 'c') == COGS_EVENT_FRAME_READY);
    CHECK(dev.parser.opcode == 0x10u);
    CHECK(dev.parser.payload_len == 3u);
    CHECK(memcmp(dev.parser.payload, "abc", 3) == 0);
    /* Parser re-arms: a second frame parses cleanly back to back. */
    CHECK(cogs_proto_feed(&dev, 0x20) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0x00) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0x00) == COGS_EVENT_FRAME_READY);
    CHECK(dev.parser.opcode == 0x20u && dev.parser.payload_len == 0u);
    /* Oversize length (2049) is rejected and resets the parser. */
    CHECK(cogs_proto_feed(&dev, 0x30) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0x01) == COGS_EVENT_NONE); /* len lo */
    CHECK(cogs_proto_feed(&dev, 0x08) == /* len hi: 0x0801 = 2049 */
          COGS_EVENT_ERROR_OVERSIZE);
    CHECK(dev.parser.state == COGS_PARSE_OPCODE);
    CHECK((cogs_reg_read(&dev, COGS_REG_STATUS) &
           COGS_STATUS_ERROR) != 0);
    /* Max legal payload 2048 is accepted. */
    CHECK(cogs_proto_feed(&dev, 0x40) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0x00) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0x08) == COGS_EVENT_NONE); /* 2048 */
    enum cogs_parse_event ev = COGS_EVENT_NONE;
    for (uint32_t i = 0; i < 2048u; i++) {
        ev = cogs_proto_feed(&dev, (uint8_t)(i & 0xFFu));
    }
    CHECK(ev == COGS_EVENT_FRAME_READY);
    CHECK(dev.parser.payload_len == 2048u);
    CHECK(dev.parser.payload[2047] == (uint8_t)(2047u & 0xFFu));
}

static void test_cancel_and_reset_recovery(void)
{
    static cogs_dev_t dev;
    cogs_dev_init(&dev);
    /* Start a frame, then cancel mid-payload. */
    CHECK(cogs_proto_feed(&dev, 0x10) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0x05) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0x00) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 'x') == COGS_EVENT_NONE);
    uint32_t gen0 = dev.generation;
    cogs_proto_cancel(&dev);
    CHECK(dev.generation == gen0 + 1u);
    CHECK(dev.parser.state == COGS_PARSE_OPCODE);
    /* Receiver resyncs: the next bytes parse as a fresh frame. */
    CHECK(cogs_proto_feed(&dev, 0x11) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0x01) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0x00) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 'z') == COGS_EVENT_FRAME_READY);
    CHECK(dev.parser.payload[0] == 'z');
    /* Mid-transfer device reset flushes the partial frame too. */
    CHECK(cogs_proto_feed(&dev, 0x22) == COGS_EVENT_NONE);
    CHECK(cogs_reg_write(&dev, COGS_REG_DATA, 0xEE) == COGS_OK);
    cogs_dev_reset(&dev);
    CHECK(dev.parser.state == COGS_PARSE_OPCODE);
    CHECK(cogs_ring_is_empty(&dev.h2c) && cogs_ring_is_empty(&dev.c2h));
}

static void test_backpressure(void)
{
    static cogs_dev_t dev;
    cogs_dev_init(&dev);
    /* Fill the 4 KiB H2C FIFO through the DATA register. */
    for (uint32_t i = 0; i < COGS_H2C_FIFO_BYTES; i++) {
        CHECK(cogs_reg_write(&dev, COGS_REG_DATA,
                             (uint8_t)i) == COGS_OK);
    }
    CHECK(cogs_ring_is_full(&dev.h2c));
    CHECK((cogs_reg_read(&dev, COGS_REG_STATUS) &
           COGS_STATUS_TX_READY) == 0);
    /* One more write is refused (backpressure), sticky error set. */
    CHECK(cogs_reg_write(&dev, COGS_REG_DATA, 0xAA) == COGS_ERR_FULL);
    CHECK((cogs_reg_read(&dev, COGS_REG_STATUS) &
           COGS_STATUS_ERROR) != 0);
    /* Draining one byte reopens TX_READY; FIFO order is preserved. */
    static uint8_t out[COGS_H2C_FIFO_BYTES];
    CHECK(cogs_ring_pop(&dev.h2c, &out[0]) == COGS_OK);
    CHECK(out[0] == 0x00u);
    CHECK((cogs_reg_read(&dev, COGS_REG_STATUS) &
           COGS_STATUS_TX_READY) != 0);
    CHECK(drain_h2c(&dev, out + 1, COGS_H2C_FIFO_BYTES - 1u) ==
          COGS_H2C_FIFO_BYTES - 1u);
    CHECK(out[1] == 0x01u && out[COGS_H2C_FIFO_BYTES - 1u] ==
                             (uint8_t)(COGS_H2C_FIFO_BYTES - 1u));
}

static void test_bus_model_phases(void)
{
    static cogs_dev_t dev;
    cogs_bus_model_t model;
    cogs_dev_init(&dev);
    cogs_bus_model_init(&model);
    /* --- Read cycle of STATUS (addr low nibble 1 via $C0E1). --- */
    CHECK(cogs_bus_model_begin(&model, 0x0E1u, false) == COGS_OK);
    CHECK(model.addr_phase && !model.data_phase);
    CHECK(!cogs_bus_model_conflict(&model));
    /* Data phase before address latch is refused. */
    CHECK(cogs_bus_model_drive_read(&model, &dev) == COGS_ERR_STATE);
    CHECK(cogs_bus_model_latch_address(&model) == COGS_OK);
    CHECK(!model.addr_phase);
    CHECK(cogs_bus_model_drive_read(&model, &dev) == COGS_OK);
    CHECK(model.data_phase && model.data_dir_to_slot);
    CHECK(!cogs_bus_model_conflict(&model));
    CHECK(model.driven_byte ==
          (COGS_STATUS_TX_READY)); /* STATUS: TX ready, nothing else */
    CHECK(cogs_bus_model_end_cycle(&model) == COGS_OK);
    CHECK(!model.data_phase && !model.addr_phase && !model.cycle_active);
    /* --- Write cycle to DATA ($C0E0). --- */
    CHECK(cogs_bus_model_begin(&model, 0x0E0u, true) == COGS_OK);
    CHECK(cogs_bus_model_sample_write(&model, &dev, 0x5A) ==
          COGS_ERR_STATE); /* before latch */
    CHECK(cogs_bus_model_latch_address(&model) == COGS_OK);
    CHECK(cogs_bus_model_sample_write(&model, &dev, 0x5A) == COGS_OK);
    CHECK(model.data_phase && !model.data_dir_to_slot);
    CHECK(!cogs_bus_model_conflict(&model));
    CHECK(cogs_bus_model_end_cycle(&model) == COGS_OK);
    CHECK(cogs_ring_count(&dev.h2c) == 1u);
    uint8_t byte = 0;
    CHECK(cogs_ring_pop(&dev.h2c, &byte) == COGS_OK && byte == 0x5Au);
    /* --- Nested begin refused; reset mid-cycle tri-states. --- */
    CHECK(cogs_bus_model_begin(&model, 0x0E5u, false) == COGS_OK);
    CHECK(cogs_bus_model_begin(&model, 0x0E5u, false) == COGS_ERR_STATE);
    CHECK(cogs_reg_write(&dev, COGS_REG_DATA, 0x77) == COGS_OK);
    uint32_t gen0 = dev.generation;
    cogs_bus_model_reset_pin(&model, &dev);
    CHECK(!model.cycle_active && !model.addr_phase && !model.data_phase);
    CHECK(dev.generation == gen0 + 1u);
    CHECK(cogs_ring_is_empty(&dev.h2c));
    /* --- End-cycle without a cycle is an error, never a conflict. --- */
    CHECK(cogs_bus_model_end_cycle(&model) == COGS_ERR_STATE);
    CHECK(!cogs_bus_model_conflict(&model));
}

static void test_static_budget(void)
{
    static cogs_dev_t dev;
    /* Static allocation only: embedded ring storage at full sizes. */
    CHECK(sizeof(dev.h2c_storage) == COGS_H2C_FIFO_BYTES);
    CHECK(sizeof(dev.c2h_storage) == COGS_C2H_FIFO_BYTES);
    CHECK(sizeof(dev.parser.payload) == COGS_FRAME_MAX_PAYLOAD);
    /* Whole core state stays far inside the 520 KiB SRAM part. */
    CHECK(sizeof(dev) < 32768u);
    CHECK(COGS_H2C_FIFO_BYTES + COGS_C2H_FIFO_BYTES == 20480u);
}

/* ---- A2-4053: paired-generation cross-core flush ---- */
static void test_paired_flush_semantics(void)
{
    static uint8_t st[16];
    cogs_ring_t ring;
    uint8_t b = 0;
    cogs_ring_init(&ring, st, sizeof(st));
    for (unsigned i = 0; i < 5; i++) {
        CHECK(cogs_ring_push(&ring, (uint8_t)i) == COGS_OK);
    }
    cogs_ring_flush_request(&ring); /* requester never writes tail */
    CHECK(ring.tail == 0u);
    CHECK(cogs_ring_flush_pending(&ring));
    CHECK(cogs_ring_is_empty(&ring)); /* logical view */
    CHECK(cogs_ring_peek(&ring, &b) == COGS_ERR_EMPTY);
    CHECK(cogs_ring_free(&ring) == 11u); /* producer stays conservative */
    CHECK(cogs_ring_push(&ring, 0x55) == COGS_OK); /* post-reset byte */
    CHECK(cogs_ring_count(&ring) == 1u);
    CHECK(!cogs_ring_is_empty(&ring));
    CHECK(cogs_ring_peek(&ring, &b) == COGS_OK && b == 0x55);
    CHECK(cogs_ring_pop(&ring, &b) == COGS_OK && b == 0x55); /* survives */
    CHECK(!cogs_ring_flush_pending(&ring));
    /* Consumer already past the snapshot: tail must not move back. */
    CHECK(cogs_ring_push(&ring, 1) == COGS_OK);
    CHECK(cogs_ring_push(&ring, 2) == COGS_OK);
    ring.flush_target = ring.tail - 1u;
    ring.flush_req++;
    CHECK(cogs_ring_pop(&ring, &b) == COGS_OK && b == 1);
    CHECK(cogs_ring_pop(&ring, &b) == COGS_OK && b == 2);
    CHECK(cogs_ring_pop(&ring, &b) == COGS_ERR_EMPTY);

    /* Full-ring flush-and-repush: logical is_empty() flips immediately,
     * but physical tail is released only when the consumer calls
     * pop()/consumer_sync() unconditionally (never gated on
     * !is_empty()). */
    cogs_ring_init(&ring, st, sizeof(st));
    for (unsigned i = 0; i < sizeof(st); i++) {
        CHECK(cogs_ring_push(&ring, (uint8_t)(i + 1u)) == COGS_OK);
    }
    CHECK(cogs_ring_is_full(&ring));
    cogs_ring_flush_request(&ring);
    CHECK(cogs_ring_is_empty(&ring));
    CHECK(cogs_ring_is_full(&ring)); /* physical tail not synced yet */
    CHECK(cogs_ring_push(&ring, 0x99) == COGS_ERR_FULL);
    CHECK(cogs_ring_pop(&ring, &b) == COGS_ERR_EMPTY); /* syncs flush */
    CHECK(!cogs_ring_flush_pending(&ring));
    CHECK(!cogs_ring_is_full(&ring));
    CHECK(cogs_ring_push(&ring, 0x99) == COGS_OK);
    CHECK(cogs_ring_pop(&ring, &b) == COGS_OK && b == 0x99);

    /* Device reset: generation paired with the bus-core ack. */
    static cogs_dev_t dev;
    cogs_dev_init(&dev);
    CHECK(!cogs_dev_ack_generation(&dev));
    CHECK(cogs_ring_push(&dev.c2h, 0x11) == COGS_OK);
    cogs_dev_reset(&dev);
    CHECK(dev.generation != dev.generation_ack);
    CHECK(cogs_dev_ack_generation(&dev));
    CHECK(dev.generation == dev.generation_ack);
    CHECK(!cogs_ring_flush_pending(&dev.c2h));
    CHECK(cogs_ring_pop(&dev.c2h, &b) == COGS_ERR_EMPTY);
    cogs_proto_cancel(&dev);
    CHECK(cogs_dev_ack_generation(&dev));
    CHECK(!cogs_dev_ack_generation(&dev));
}

#define RACE_BYTES 400000u
static cogs_ring_t race_ring;
static uint8_t race_st[64];
static volatile int race_done;
static volatile unsigned race_errors;
static volatile unsigned race_jumps;

static void *race_producer(void *arg)
{
    (void)arg;
    for (uint32_t i = 1; i <= RACE_BYTES;) {
        if (cogs_ring_push(&race_ring, (uint8_t)i) == COGS_OK) {
            i++;
        }
    }
    race_done = 1;
    return NULL;
}

static void *race_requester(void *arg)
{
    (void)arg;
    while (!race_done) {
        cogs_ring_flush_request(&race_ring);
        for (volatile int k = 0; k < 2000; k++) {
        }
    }
    return NULL;
}

static void test_full_ring_flush_liveness(void)
{
    static cogs_dev_t dev;
    uint8_t b = 0;
    cogs_dev_init(&dev);
    bool filled = true;
    for (uint32_t i = 0; i < COGS_C2H_FIFO_BYTES; i++) {
        if (cogs_ring_push(&dev.c2h, (uint8_t)i) != COGS_OK) {
            filled = false;
        }
    }
    CHECK(filled);
    CHECK(cogs_ring_is_full(&dev.c2h));
    CHECK(cogs_ring_count(&dev.c2h) == COGS_C2H_FIFO_BYTES);
    uint32_t gen0 = dev.generation;
    /* FLUSH_C2H is handled by the sole c2h consumer (bus core), so a
     * full ring must release physical tail and accept a new push. */
    CHECK(cogs_reg_write(&dev, COGS_REG_CONTROL,
                         COGS_CONTROL_FLUSH_C2H) == COGS_OK);
    CHECK(cogs_ring_is_empty(&dev.c2h));
    CHECK(!cogs_ring_is_full(&dev.c2h));
    CHECK(cogs_ring_count(&dev.c2h) == 0u);
    CHECK(!cogs_ring_flush_pending(&dev.c2h));
    CHECK(cogs_ring_push(&dev.c2h, 0xA5) == COGS_OK);
    CHECK(cogs_ring_pop(&dev.c2h, &b) == COGS_OK && b == 0xA5);
    CHECK(dev.generation == gen0);
}

static void test_flush_race_stress(void)
{
    pthread_t p, r;
    uint8_t b = 0;
    uint32_t prev_idx = 0;
    int have_prev = 0;
    cogs_ring_init(&race_ring, race_st, sizeof(race_st));
    race_done = 0;
    pthread_create(&p, NULL, race_producer, NULL);
    pthread_create(&r, NULL, race_requester, NULL);
    for (;;) {
        uint32_t used = race_ring.head - race_ring.tail;
        if (used > sizeof(race_st)) {
            race_errors++;
        }
        if (cogs_ring_count(&race_ring) > sizeof(race_st)) {
            race_errors++; /* logical count underflowed */
        }
        {
            /* Const logical view must stay within one physical ring
             * while concurrent flush requests advance flush_target. */
            uint32_t tail_before = race_ring.tail;
            uint8_t pb = 0;
            if (cogs_ring_peek(&race_ring, &pb) == COGS_OK) {
                int plausible = 0;
                for (uint32_t k = 0; k <= sizeof(race_st); k++) {
                    if ((uint8_t)(tail_before + k + 1u) == pb) {
                        plausible = 1;
                        break;
                    }
                }
                if (!plausible) {
                    race_errors++; /* peek returned a byte outside [tail, head] */
                }
                if (cogs_ring_count(&race_ring) > sizeof(race_st)) {
                    race_errors++;
                }
            }
        }
        uint32_t t0 = race_ring.tail;
        if (cogs_ring_pop(&race_ring, &b) == COGS_OK) {
            uint32_t idx = race_ring.tail - 1u;
            if ((uint8_t)(idx + 1u) != b || idx - t0 > sizeof(race_st)) {
                race_errors++; /* byte/index mismatch or skip > capacity */
            }
            /* Strictly forward by 32-bit index: never replays or
             * reorders. Each sync skips at most one full ring (checked
             * above against t0), but a pop may apply a flush and then
             * return EMPTY, so the cumulative gap between delivered
             * bytes can span several flushes and exceed capacity. */
            if (have_prev && (int32_t)(idx - prev_idx) <= 0) {
                race_errors++;
            }
            if (have_prev && idx != prev_idx + 1u) {
                race_jumps++;
            }
            prev_idx = idx;
            have_prev = 1;
        } else if (race_done && race_ring.head == race_ring.tail) {
            break;
        }
    }
    pthread_join(p, NULL);
    pthread_join(r, NULL);
    CHECK(race_errors == 0u);
    CHECK(race_ring.head == RACE_BYTES);
    printf("flush race: %u flush skips observed, %u errors\n", race_jumps,
           race_errors);
}

/* ---- A2-4087 Phase 1C ---- */
static void test_late_token_sentinel(void)
{
    static cogs_dev_t dev;
    uint8_t b;
    cogs_dev_init(&dev);
    CHECK(cogs_bus_write_sample(&dev, COGS_REG_DATA, COGS_PIO_LATE_TOKEN) ==
          COGS_ERR_STATE);
    CHECK(dev.late_write_tokens == 1u);
    CHECK(cogs_ring_is_empty(&dev.h2c)); /* garbage never enqueued */
    CHECK(cogs_bus_write_sample(&dev, COGS_REG_DATA, 0x000000A5u) == COGS_OK);
    CHECK(cogs_ring_pop(&dev.h2c, &b) == COGS_OK && b == 0xA5u);
    CHECK(cogs_bus_write_sample(&dev, COGS_REG_CDA, COGS_PIO_LATE_TOKEN) ==
          COGS_ERR_STATE);
    CHECK(dev.late_write_tokens == 2u);
    CHECK(cogs_reg_read(&dev, COGS_REG_CDA) == dev.cda);
}

static void test_wire_caps_query(void)
{
    static cogs_dev_t dev;
    uint8_t out[16];
    uint32_t n;
    cogs_dev_init(&dev);
    CHECK(cogs_proto_feed(&dev, COGS_OP_CAPS) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0) == COGS_EVENT_FRAME_READY);
    CHECK(cogs_proto_service_core_frame(&dev) == 1);
    n = 0;
    while (n < sizeof(out) && cogs_ring_pop(&dev.c2h, &out[n]) == COGS_OK) {
        n++;
    }
    CHECK(n == 3u + COGS_CAPS_PAYLOAD_BYTES);
    CHECK(out[0] == COGS_OP_CAPS && out[1] == COGS_CAPS_PAYLOAD_BYTES &&
          out[2] == 0u);
    CHECK(out[3] == 0x86u && out[4] == COGS_OPEN_REG_GENERATION);
    CHECK(((uint32_t)out[5] | ((uint32_t)out[6] << 8) |
           ((uint32_t)out[7] << 16) | ((uint32_t)out[8] << 24)) ==
          cogs_caps());
    CHECK(out[9] == cogs_legacy_caps());
    /* Malformed request (payload) answers an ERROR frame. */
    CHECK(cogs_proto_feed(&dev, COGS_OP_CAPS) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 1) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0x55) == COGS_EVENT_FRAME_READY);
    CHECK(cogs_proto_service_core_frame(&dev) == 1);
    n = 0;
    while (n < sizeof(out) && cogs_ring_pop(&dev.c2h, &out[n]) == COGS_OK) {
        n++;
    }
    CHECK(n == 4u && out[0] == COGS_OP_ERROR && out[3] == COGS_WIRE_ERR_PARAM);
    /* Non-core opcode is left to the service layer. */
    CHECK(cogs_proto_feed(&dev, 0x10) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0) == COGS_EVENT_NONE);
    CHECK(cogs_proto_feed(&dev, 0) == COGS_EVENT_FRAME_READY);
    CHECK(cogs_proto_service_core_frame(&dev) == 0);
    CHECK(cogs_ring_is_empty(&dev.c2h));
}

static void test_wire_error_mapping(void)
{
    CHECK(cogs_wire_error_w5500(5) == COGS_WIRE_OK);
    CHECK(cogs_wire_error_w5500(COGS_W5500_ERR_PARAM) == COGS_WIRE_ERR_PARAM);
    CHECK(cogs_wire_error_w5500(COGS_W5500_ERR_SPI) == COGS_WIRE_ERR_SPI);
    CHECK(cogs_wire_error_w5500(COGS_W5500_ERR_TIMEOUT) ==
          COGS_WIRE_ERR_TIMEOUT);
    CHECK(cogs_wire_error_w5500(COGS_W5500_ERR_NOSOCK) == COGS_WIRE_ERR_NOSOCK);
    CHECK(cogs_wire_error_w5500(COGS_W5500_ERR_STATE) == COGS_WIRE_ERR_STATE);
    CHECK(cogs_wire_error_w5500(COGS_W5500_ERR_CHIP) == COGS_WIRE_ERR_CHIP);
    CHECK(cogs_wire_error_w5500(COGS_W5500_ERR_LINK) == COGS_WIRE_ERR_LINK);
    CHECK(cogs_wire_error_w5500(COGS_W5500_ERR_STALE) == COGS_WIRE_ERR_STALE);
    CHECK(cogs_wire_error_w5500(-99) == COGS_WIRE_ERR_UNKNOWN);
    CHECK(cogs_wire_error_core(COGS_ERR_FULL) == COGS_WIRE_ERR_FULL);
    CHECK(cogs_wire_error_core(COGS_ERR_OVERSIZE) == COGS_WIRE_ERR_PARAM);
    CHECK(cogs_wire_error_core(COGS_ERR_STATE) == COGS_WIRE_ERR_STATE);
    CHECK(cogs_wire_error_core(-42) == COGS_WIRE_ERR_UNKNOWN);
}

int main(void)
{
    test_pinmap_contract();
    test_ring_basics();
    test_register_contract();
    test_rxhi_latch_and_bulk();
    test_control_pulses();
    test_frame_parser();
    test_cancel_and_reset_recovery();
    test_backpressure();
    test_bus_model_phases();
    test_static_budget();
    test_paired_flush_semantics();
    test_full_ring_flush_liveness();
    test_flush_race_stress();
    test_late_token_sentinel();
    test_wire_caps_query();
    test_wire_error_mapping();
    printf("open-cogs proto tests: %d checks, %d failed\n", checks_run,
           checks_failed);
    if (checks_failed == 0) {
        printf("PASS\n");
        return 0;
    }
    return 1;
}
