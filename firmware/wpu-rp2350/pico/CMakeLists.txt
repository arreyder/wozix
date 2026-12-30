# Pico SDK cross-build hook for the WPU RP2350 firmware (RP2350B/Pico 2).
#
# This file is NOT exercised by host CI, and the first cross-build is a bench
# bring-up step with the owner present (see
# docs/hardware/wpu/rp2350-bsp-architecture.md, "Bench bring-up").  It links
# the same core objects that `make test` covers on the host, plus the bus
# decoder that must be written against the probed GPIO map.
#
# A2-1824: a missing Pico SDK is surfaced as an explicit WPU-PICO-SKIP
# "not qualified" verdict (the Makefile 'pico' target stays green for host
# CI; a direct configure fails loudly with the same token; 'make pico-check'
# is the loud variant for bench/qualification runs).
cmake_minimum_required(VERSION 3.13)

if (NOT DEFINED PICO_SDK_PATH AND DEFINED ENV{PICO_SDK_PATH})
    set(PICO_SDK_PATH $ENV{PICO_SDK_PATH})
endif()
if (NOT DEFINED PICO_SDK_PATH OR "${PICO_SDK_PATH}" STREQUAL "")
    message(FATAL_ERROR "WPU-PICO-SKIP: PICO_SDK_PATH is not set - pico cross-build not qualified (use: make -C firmware/wpu-rp2350 pico)")
endif()
if (NOT EXISTS "${PICO_SDK_PATH}/external/pico_sdk_import.cmake")
    message(FATAL_ERROR "WPU-PICO-SKIP: no pico-sdk at ${PICO_SDK_PATH} - pico cross-build not qualified")
endif()

# PICO_BOARD is global to a build tree. The default stays pico2 for the
# standalone and cogs-open images. The Slot-1 image needs the vendored
# RP2350B header in ./boards (A2-3603 VAR-01), so it is built opt-in, in
# its own build directory, with -DPICO_BOARD=a2pico2 (`make pico-slot1`).
list(APPEND PICO_BOARD_HEADER_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/boards)
set(PICO_BOARD pico2 CACHE STRING "Board type (pico2; a2pico2 = Slot-1 only)")

# A2-1865: route stdio over the Pico 2 WH USB CDC for standalone bring-up.
# OFF keeps the default UART stdio (bench slot decode first).
set(WPU_PICO_USB_STDIO OFF CACHE BOOL
    "Enable USB CDC stdio on the Pico 2 WH dev target (A2-1865)")

# A2-1882: link the GH20 chain predictor into the slot submit path.
# OFF keeps the pre-A2-1882 image (the slot glue is not part of the
# baseline target); ON adds the slot glue, the flag-gated port and the
# static tool core (freestanding, pico-sdk newlib runtime).
set(WPU_GH20_PREDICT OFF CACHE BOOL
    "Enable the GH20 chain predictor in the slot submit path (A2-1882)")

include(${PICO_SDK_PATH}/external/pico_sdk_import.cmake)
project(wpu_rp2350 C CXX ASM)

# A2-1877/A2-1898: PICO_STACK_SIZE is a compile definition consumed by crt0.S
# (a plain CMake cache variable never reached the link: __StackTop-__StackBottom
# stayed 0x800).  The core-0 stack lives in SCRATCH_Y (4 KiB), so 0x1000 is the
# whole bank; the 36 KiB wpu_verify scratch moved to static storage instead.
set(WPU_PICO_STACK_SIZE 0x1000 CACHE STRING "Core-0 main stack (A2-1877/A2-1898, <= 0x1000)")

# A2-1900: the clean-slate open CoGS target (main_cogs_open.c) builds
# alongside the reference target.  It shares the WPU core/runtime sources,
# adds the bus-safe startup, the placeholder board descriptor and the W5500
# seam, and emits its own .uf2/.elf/.map.  A missing SDK still fails this
# configure loudly with the WPU-PICO-SKIP token (the Makefile's 'pico'
# target keeps host CI green).
set(WPU_A2PICO2_SLOT1_ARMED OFF CACHE BOOL
    "Arm the Slot-1 fast WPU (A2-3627): CONTINUITY_VERIFIED descriptor + fast plane")
# A2-3798 / gh#50: compile the bounded $C180-$C186 executable ROM template
# on the cold IOSEL path.  Off by default; the default/armed images remain
# DEVSEL-only (never drive IOSEL).  Never flashed by automation.
set(WPU_A2PICO2_SLOT1_EXEC_ROM OFF CACHE BOOL
    "Enable the bounded Slot-1 executable ROM template at $C180-$C186 (A2-3798)")
# A2-3659: unseated bench latency self-test (gpio_set_inover + dbg_padoe).
# Off by default and compiled OUT of pico-slot1 / pico-slot1-armed.
set(WPU_SELFTEST_BENCH OFF CACHE BOOL
    "Build the unseated Slot-1 bench latency self-test (A2-3659)")
set(WPU_BUILD_COGS_OPEN ON CACHE BOOL
    "Build the clean-slate open CoGS firmware target (A2-1900)")

pico_sdk_init()

# Shared hardware-independent objects: exactly what `make test` covers on
# the host, so the cross-build cannot drift from the tested core.
set(WPU_COMMON_SOURCES
    ../src/wpu_crc.c
    ../src/wpu_ring.c
    ../src/wpu_proto.c
    ../src/wpu_board_a2pico2.c
    # A2-3598: standard A2Pico2 Slot-1 pinout/window/reset portable logic.
    ../src/wpu_a2pico2_slot1.c
    # A2-3798: bounded Slot-1 executable ROM snapshot template.
    ../src/wpu_a2pico2_slot1_rom.c
    ../src/wpu_board_cogs.c
    # A2-1870: standalone Pico 2 WH USB CDC framed transport.
    ../src/wpu_usb_cdc.c
    # A2-1865: the module runtime (wpu_mod_v1 verifier/VM) and the RP2350
    # LOAD/EXEC bridge ship in the firmware image.
    ../../wpu-runtime/src/wpu_verify.c
    ../../wpu-runtime/src/wpu_vm.c
    ../../wpu-runtime/src/wpu_rp2350_bridge.c
)

if (PICO_BOARD STREQUAL "a2pico2")
    set(WPU_SLOT1_BOARD ON)
else()
    set(WPU_SLOT1_BOARD OFF)
endif()

if (NOT WPU_SLOT1_BOARD)
# A2-1877: single standalone USB CDC entry (A2-1875 main_cdc.c +
# A2-1876 pico_stdio_usb transport); see main_cdc.c header.  A2-1912 folded
# the A2-1882/A2-1888 GH20 predictor self-test into this entry.
add_executable(wpu-rp2350-firmware
    main_cdc.c
    ${WPU_COMMON_SOURCES}
)
target_include_directories(wpu-rp2350-firmware PRIVATE
    ../include
    ../../wpu-runtime/include)
target_link_libraries(wpu-rp2350-firmware PRIVATE pico_stdlib)
target_compile_definitions(wpu-rp2350-firmware PRIVATE
    PICO_STACK_SIZE=${WPU_PICO_STACK_SIZE})

# A2-1882: optional GH20 predictor in the real slot submit path.
if (WPU_GH20_PREDICT)
    set(WPU_GH20_SOURCES
        ${CMAKE_CURRENT_SOURCE_DIR}/../wpu_mmio.c
        ${CMAKE_CURRENT_SOURCE_DIR}/../wpu_predict.c
        ${CMAKE_CURRENT_SOURCE_DIR}/../wpu_firmware.c
        ${CMAKE_CURRENT_SOURCE_DIR}/../wpu_gh20_predict.c
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../tools/wpu-predictor/wpu_predictor.c)
    target_sources(wpu-rp2350-firmware PRIVATE ${WPU_GH20_SOURCES})
    target_include_directories(wpu-rp2350-firmware PRIVATE
        ..
        ../../../tools/wpu-predictor)
    # A2-1882/A2-1888: link the flag-gated port.
    # A2-1890 size budget: the slot glue inits the port at capacity 32 and
    # interns only the 15-byte a2tr symbol families, so the target sizes
    # its core tables for that (WP_MAX_CAPACITY=32, WP_STR_LEN=16) and the
    # added sources are size-optimised (target Release is -O3).  The host
    # gates build the same sources with the default 64/40 and must remain
    # decision-identical.
    target_compile_definitions(wpu-rp2350-firmware PRIVATE
        WPU_GH20_PREDICT=1 WPU_RP2350=1
        WP_FREESTANDING=1 WP_FREESTANDING_NO_SHIMS=1
        WP_MAX_CAPACITY=32 WP_STR_LEN=16)
    set_source_files_properties(${WPU_GH20_SOURCES} PROPERTIES
        COMPILE_OPTIONS "-Os")
endif()

# A2-1877: -fstack-usage under the real SDK for the stack audit (.su files).
# A2-1884: -fcallgraph-info=su feeds tools/a2stack.py for the linked-ELF stack gate.
target_compile_options(wpu-rp2350-firmware PRIVATE -fstack-usage -fcallgraph-info=su)

# The slot bus decoder is bench bring-up work: it feeds wpu_proto_feed() from
# PIO/DMA once the GPIO map is probed.  Until then the firmware only answers
# nothing on the wire, by construction.
pico_enable_stdio_usb(wpu-rp2350-firmware ${WPU_PICO_USB_STDIO})
if (WPU_PICO_USB_STDIO)
    pico_enable_stdio_uart(wpu-rp2350-firmware 0)
else()
    pico_enable_stdio_uart(wpu-rp2350-firmware 1)
endif()
# A2-1876: emit .uf2/.bin/.map/.dis next to the .elf (picotool fetched by SDK).
pico_add_extra_outputs(wpu-rp2350-firmware)

if (WPU_BUILD_COGS_OPEN)
    add_executable(wpu-rp2350-cogs-open-firmware
        main_cogs_open.c
        ../src/wpu_board_cogs_open.c
        ../src/wpu_gpio_safe.c
        # A2-1900: the W5500 seam is linked as its own module; it stays
        # disabled until the continuity record gives it real SPI pins.
        ../src/w5500_spi.c
        ${WPU_COMMON_SOURCES}
    )
    target_include_directories(wpu-rp2350-cogs-open-firmware PRIVATE
        ../include
        ../../wpu-runtime/include)
    target_link_libraries(wpu-rp2350-cogs-open-firmware PRIVATE pico_stdlib)
    target_compile_definitions(wpu-rp2350-cogs-open-firmware PRIVATE
        PICO_STACK_SIZE=${WPU_PICO_STACK_SIZE})
    target_compile_options(wpu-rp2350-cogs-open-firmware PRIVATE
        -fstack-usage -fcallgraph-info=su)
    pico_enable_stdio_usb(wpu-rp2350-cogs-open-firmware ${WPU_PICO_USB_STDIO})
    if (WPU_PICO_USB_STDIO)
        pico_enable_stdio_uart(wpu-rp2350-cogs-open-firmware 0)
    else()
        pico_enable_stdio_uart(wpu-rp2350-cogs-open-firmware 1)
    endif()
    pico_add_extra_outputs(wpu-rp2350-cogs-open-firmware)
endif()
endif() # NOT WPU_SLOT1_BOARD

# A2-3598/A2-3659: standard A2Pico2 (RP2350B) Slot-1 non-booting WPU target
# on the vendored upstream MIT oliverschmidt/a2pico @ 3dde515a core
# (pico/vendor/a2pico/a2pico2.c + a2pico2.pio + a2pico.h, unmodified).
# Upstream a2pico_init() owns the PIO0 addr/read/write state machines;
# Core 1 serves Slot-1 DEVSEL reads from the 16-byte shadow bank and only
# Slot 1 DEVSEL reads ever drive D0..D7. Core 0 runs the armed fast-plane
# worker plus stdio telemetry. Built only for PICO_BOARD=a2pico2.
if (WPU_SLOT1_BOARD)
if (WPU_SELFTEST_BENCH)
    set(WPU_SLOT1_EXE wpu-rp2350-a2pico2-slot1-selftest)
    set(WPU_SLOT1_ARMED_EFFECTIVE 1)
elseif (WPU_A2PICO2_SLOT1_EXEC_ROM)
    set(WPU_SLOT1_EXE wpu-rp2350-a2pico2-slot1-exec)
    set(WPU_SLOT1_ARMED_EFFECTIVE 1)
elseif (WPU_A2PICO2_SLOT1_ARMED)
    set(WPU_SLOT1_EXE wpu-rp2350-a2pico2-slot1-armed)
    set(WPU_SLOT1_ARMED_EFFECTIVE 1)
else()
    set(WPU_SLOT1_EXE wpu-rp2350-a2pico2-slot1)
    set(WPU_SLOT1_ARMED_EFFECTIVE 0)
endif()
add_executable(${WPU_SLOT1_EXE}
    main_a2pico2_slot1.c
    ${CMAKE_CURRENT_SOURCE_DIR}/vendor/a2pico/a2pico2.c
    ../src/wpu_a2pico2_slot1_fast.c
    # A2-4294 (gh#118/gh#99): Slot-1 A2Pico2 GFX HAL bridge + portable core.
    ../src/wpu_a2pico2_slot1_gfx.c
    ../../wpu-gfx/src/wpu_gfx_core.c
    ../src/wpu_rt_fast.c
    # A2-4279/A2-4294: resource store consumed by wpu_rt_fast.c; this
    # source was missing from the Slot-1 link (host Makefile SRCS had it).
    ../src/wpu_res_store.c
    ../src/wpu_sd_cache.c
    ../wpu_predict.c
    # A2-3603 SAFE-01: bus-safe startup gate consulted before arming.
    ../src/wpu_gpio_safe.c
    ${WPU_COMMON_SOURCES}
)
target_include_directories(${WPU_SLOT1_EXE} PRIVATE
    ../include
    ..
    ../../wpu-runtime/include
    ../../wpu-gfx/include
    ${CMAKE_CURRENT_SOURCE_DIR}/vendor/a2pico)
target_link_libraries(${WPU_SLOT1_EXE} PRIVATE pico_stdlib pico_multicore hardware_pio hardware_gpio hardware_structs hardware_clocks hardware_sync hardware_adc hardware_flash hardware_timer)
target_compile_definitions(${WPU_SLOT1_EXE} PRIVATE
    PICO_STACK_SIZE=${WPU_PICO_STACK_SIZE}
    WPU_A2PICO2_SLOT1_ARMED=$<BOOL:${WPU_SLOT1_ARMED_EFFECTIVE}>
    WPU_A2PICO2_SLOT1_EXEC_ROM=$<BOOL:${WPU_A2PICO2_SLOT1_EXEC_ROM}>
    WPU_SELFTEST_BENCH=$<BOOL:${WPU_SELFTEST_BENCH}>)
target_compile_options(${WPU_SLOT1_EXE} PRIVATE
    -fstack-usage -fcallgraph-info=su)
# A2-3643: execute the whole Slot-1 image (armed and un-armed, via
# ${WPU_SLOT1_EXE}) from RP2350B SRAM instead of XIP QSPI flash, so
# Core 1's bus loop never stalls on a flash miss inside the ~450 ns
# ENBL window. The image still boots from W25Q080 flash (crt0 copies
# it to RAM); verify with `picotool info -a` (RAM binary type).
pico_set_binary_type(${WPU_SLOT1_EXE} copy_to_ram)
pico_generate_pio_header(${WPU_SLOT1_EXE}
    ${CMAKE_CURRENT_SOURCE_DIR}/vendor/a2pico/a2pico2.pio)
pico_enable_stdio_usb(${WPU_SLOT1_EXE} ${WPU_PICO_USB_STDIO})
if (WPU_PICO_USB_STDIO)
    pico_enable_stdio_uart(${WPU_SLOT1_EXE} 0)
else()
    pico_enable_stdio_uart(${WPU_SLOT1_EXE} 1)
endif()
pico_add_extra_outputs(${WPU_SLOT1_EXE})
endif() # WPU_SLOT1_BOARD
