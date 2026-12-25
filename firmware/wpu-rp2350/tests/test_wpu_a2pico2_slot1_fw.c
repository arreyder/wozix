/* test_wpu_a2pico2_slot1_fw.c - host wrapper tests for the default
 * (non-armed) Slot-1 firmware on the vendored upstream a2pico2 core
 * (A2-3607/A2-3659). The UNPROBED build must pass the continuity gate
 * without touching a single GPIO/PIO register and never call
 * a2pico_init(). */
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#include "fake_pico.h"
#include "hardware/structs/busctrl.h"
#include "wpu_a2pico2_slot1.h"
#include "wpu_a2pico2_slot1_fast.h"
#include "wpu_gpio_safe.h"

#define main wpu_fw_main
#include "../pico/main_a2pico2_slot1.c"
#undef main

static int checks;
static int failures;
static int sleep_calls;

#define CHECK(cond)                                                       \
    do {                                                                  \
        checks++;                                                         \
        if (!(cond)) {                                                    \
            failures++;                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,       \
                    #cond);                                               \
        }                                                                 \
    } while (0)

static void sleep_exit_hook(uint32_t ms)
{
    (void)ms;
    sleep_calls++;
    longjmp(fake_state.done, 1);
}

static void test_unprobed_gate_is_bus_silent(void)
{
    unsigned i;
    int jumped;

    fake_state_reset();
    sleep_calls = 0;
    fake_state.sleep_hook = sleep_exit_hook;

    jumped = setjmp(fake_state.done);
    if (jumped == 0)
        wpu_fw_main();

    CHECK(jumped != 0);
    CHECK(sleep_calls >= 1);
    CHECK(wpu_bus_safe_locked(&g_safe) == 0);
    CHECK(g_armed == 0u);
    CHECK(g_sm_enabled == 0u);
    CHECK(g_diag_stage == 0u);
    CHECK(g_active_shadow == g_shadow_idle);
    CHECK(g_shadow_idle[WPU_S1F_REG_ID0] == WPU_S1F_ID0);
    CHECK(g_shadow_idle[WPU_S1F_REG_ID1] == WPU_S1F_ID1);
    CHECK(g_shadow_idle[WPU_S1F_REG_SLOT] == WPU_S1F_SLOT);
    CHECK(g_shadow_idle[WPU_S1F_REG_CAPS] == WPU_S1F_CAPS);
    for (i = 4u; i < WPU_A2P2_WINDOW_LEN; i++)
        CHECK(g_shadow_idle[i] == 0u);

    /* NEVER call a2pico_init(): no clock/adc/multicore/PIO/GPIO touches. */
    CHECK(fake_state.clock_set_calls == 0u);
    CHECK(fake_state.adc_init_calls == 0u);
    CHECK(fake_state.flash_cmd_calls == 0u);
    CHECK(fake_state.core1_launch_calls == 0u);
    CHECK(fake_state.pio_prog_added == 0u);
    CHECK(fake_state.pio_gpio_init_calls == 0u);
    CHECK(fake_state.pio_sm_init_calls == 0u);
    CHECK(fake_state.sm_claim_pio0 == 0u);
    CHECK(fake_state.sm_enabled_pio0 == 0u);
    CHECK(fake_state.gpio_init_calls == 0u);
    CHECK(fake_state.gpio_set_function_calls == 0u);
    CHECK(fake_state.gpio_put_calls == 0u);
    CHECK(fake_state.gpio_set_dir_calls == 0u);
    CHECK(fake_state.gpio_set_inover_calls == 0u);
    CHECK(fake_state.gpio_set_drive_calls == 0u);
    CHECK(fake_state.gpio_set_hyst_calls == 0u);
    for (i = 0u; i < 48u; i++) {
        CHECK(fake_state.func[i] == -1);
        CHECK(fake_state.dir[i] == -1);
    }
}

/* FW-01 runtime variant gate: a QFN-60 Lite package (package_sel bit 0)
 * must stay in the bus-silent loop with zero PIO/GPIO setup and zero
 * Core-1 launch, even when the build/descriptor would otherwise arm. */
static void test_lite_package_gate_is_bus_silent(void)
{
    unsigned i;
    int jumped;

    fake_state_reset();
    fake_sysinfo.package_sel = 1u;
    sleep_calls = 0;
    fake_state.sleep_hook = sleep_exit_hook;

    jumped = setjmp(fake_state.done);
    if (jumped == 0)
        wpu_fw_main();

    CHECK(jumped != 0);
    CHECK(sleep_calls >= 1);
    CHECK(wpu_a2pico2_is_lite_package(fake_sysinfo.package_sel) == 1);
    CHECK(wpu_a2pico2_slot1_supported(fake_sysinfo.package_sel,
                                      PICO_RP2350A) == 0);
    CHECK(wpu_bus_safe_locked(&g_safe) == 0);
    CHECK(g_armed == 0u);
    CHECK(g_sm_enabled == 0u);
    CHECK(g_diag_stage == 0u);
    CHECK(g_active_shadow == g_shadow_idle);
    CHECK(fake_state.clock_set_calls == 0u);
    CHECK(fake_state.adc_init_calls == 0u);
    CHECK(fake_state.flash_cmd_calls == 0u);
    CHECK(fake_state.core1_launch_calls == 0u);
    CHECK(fake_state.pio_prog_added == 0u);
    CHECK(fake_state.pio_gpio_init_calls == 0u);
    CHECK(fake_state.pio_sm_init_calls == 0u);
    CHECK(fake_state.sm_claim_pio0 == 0u);
    CHECK(fake_state.sm_enabled_pio0 == 0u);
    CHECK(fake_state.gpio_init_calls == 0u);
    CHECK(fake_state.gpio_set_function_calls == 0u);
    CHECK(fake_state.gpio_put_calls == 0u);
    CHECK(fake_state.gpio_set_dir_calls == 0u);
    CHECK(fake_state.gpio_set_drive_calls == 0u);
    CHECK(fake_state.gpio_set_hyst_calls == 0u);
    for (i = 0u; i < 48u; i++) {
        CHECK(fake_state.func[i] == -1);
        CHECK(fake_state.dir[i] == -1);
    }
    fake_sysinfo.package_sel = 0u;
}

static void test_shadow_init_and_unarmed_led(void)
{
    unsigned i;

    wpu_shadow_init();
    CHECK(g_active_shadow == g_shadow_idle);
    CHECK(g_shadow_idle[WPU_S1F_REG_ID0] == 'W');
    CHECK(g_shadow_idle[WPU_S1F_REG_ID1] == 'P');
    CHECK(g_shadow_idle[WPU_S1F_REG_SLOT] == 1u);
    CHECK(g_shadow_idle[WPU_S1F_REG_CAPS] == 0x1Fu);
    for (i = 4u; i < 16u; i++)
        CHECK(g_shadow_idle[i] == 0u);

    fake_state_reset();
    g_armed = 0u;
    g_diag_stage = 0u;
    g_led_state = 0;
    wpu_led_tick(0u);
    wpu_led_tick(5000u);
    CHECK(fake_state.gpio_put_calls == 0u);
    CHECK(g_led_state == 0);
}

static void test_upstream_led_and_pin_constants(void)
{
    CHECK(a2pico_led() == 28);
    CHECK(WPU_A2P2_GPIO_LED == 28u);
    CHECK(WPU_A2P2_GPIO_ENBL == 26u);
    CHECK(WPU_A2P2_GPIO_RESET == 27u);
    CHECK(WPU_A2P2_GPIO_DATA == 14u);
    CHECK(WPU_A2P2_GPIO_RW == 22u);
}

int main(void)
{
    test_upstream_led_and_pin_constants();
    test_unprobed_gate_is_bus_silent();
    test_lite_package_gate_is_bus_silent();
    test_shadow_init_and_unarmed_led();
    printf("test_wpu_a2pico2_slot1_fw: %d checks, %d failures\n", checks,
           failures);
    return failures == 0 ? 0 : 1;
}
