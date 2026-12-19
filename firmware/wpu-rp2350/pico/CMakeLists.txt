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

set(PICO_BOARD pico2 CACHE STRING "Board type (RP2350)")

# A2-1865: route stdio over the Pico 2 WH USB CDC for standalone bring-up.
# OFF keeps the default UART stdio (bench slot decode first).
set(WPU_PICO_USB_STDIO OFF CACHE BOOL
    "Enable USB CDC stdio on the Pico 2 WH dev target (A2-1865)")

include(${PICO_SDK_PATH}/external/pico_sdk_import.cmake)
project(wpu_rp2350 C CXX ASM)

# A2-1875: the wpu_verify dataflow needs ~37 KiB of stack (worst case in the
# -fstack-usage audit); the SDK default would overflow on the first LOAD_END.
# A 48 KiB main stack keeps the module loader viable until the verifier
# scratch moves to static/arena storage.
set(PICO_STACK_SIZE 0xC000 CACHE STRING "Main stack size (A2-1875)")

pico_sdk_init()

add_executable(wpu-rp2350-firmware
    ../src/wpu_crc.c
    ../src/wpu_ring.c
    ../src/wpu_proto.c
    ../src/wpu_board_a2pico2.c
    ../src/wpu_board_cogs.c
    # A2-1870: standalone Pico 2 WH USB CDC framed transport.
    ../src/wpu_usb_cdc.c
    # A2-1865: the module runtime (wpu_mod_v1 verifier/VM) and the RP2350
    # LOAD/EXEC bridge ship in the firmware image.
    ../../wpu-runtime/src/wpu_verify.c
    ../../wpu-runtime/src/wpu_vm.c
    ../../wpu-runtime/src/wpu_rp2350_bridge.c
)
target_include_directories(wpu-rp2350-firmware PRIVATE
    ../include
    ../../wpu-runtime/include)
target_link_libraries(wpu-rp2350-firmware PRIVATE pico_stdlib)

# The slot bus decoder is bench bring-up work: it feeds wpu_proto_feed() from
# PIO/DMA once the GPIO map is probed.  Until then the firmware only answers
# nothing on the wire, by construction.
pico_enable_stdio_usb(wpu-rp2350-firmware ${WPU_PICO_USB_STDIO})
pico_enable_stdio_uart(wpu-rp2350-firmware 1)

# A2-1875: standalone Pico 2 WH USB CDC firmware.  The same core + module
# runtime, but the transport is TinyUSB CDC (main_cdc.c) instead of the
# Apple II slot window: a spare Pico 2 WH needs no //e at all.
add_executable(wpu-rp2350-cdc
    main_cdc.c
    ../src/wpu_crc.c
    ../src/wpu_ring.c
    ../src/wpu_proto.c
    ../src/wpu_board_a2pico2.c
    ../src/wpu_board_cogs.c
    ../src/wpu_usb_cdc.c
    ../../wpu-runtime/src/wpu_verify.c
    ../../wpu-runtime/src/wpu_vm.c
    ../../wpu-runtime/src/wpu_rp2350_bridge.c
)
target_include_directories(wpu-rp2350-cdc PRIVATE
    ../include
    ../../wpu-runtime/include)
target_link_libraries(wpu-rp2350-cdc PRIVATE pico_stdlib tinyusb_device)
pico_enable_stdio_usb(wpu-rp2350-cdc 0)
pico_enable_stdio_uart(wpu-rp2350-cdc 1)
