# Pico SDK cross-build hook for the WPU RP2350 firmware (RP2350B/Pico 2).
#
# This file is NOT exercised by host CI, and the first cross-build is a bench
# bring-up step with the owner present (see
# docs/hardware/wpu/rp2350-bsp-architecture.md, "Bench bring-up").  It links
# the same core objects that `make test` covers on the host, plus the bus
# decoder that must be written against the probed GPIO map.
cmake_minimum_required(VERSION 3.13)

if (NOT DEFINED PICO_SDK_PATH AND DEFINED ENV{PICO_SDK_PATH})
    set(PICO_SDK_PATH $ENV{PICO_SDK_PATH})
endif()
if (NOT DEFINED PICO_SDK_PATH)
    message(FATAL_ERROR "PICO_SDK_PATH is not set; use the Makefile 'pico' target")
endif()

set(PICO_BOARD pico2 CACHE STRING "Board type (RP2350)")

include(${PICO_SDK_PATH}/external/pico_sdk_import.cmake)
project(wpu_rp2350 C CXX ASM)

pico_sdk_init()

add_executable(wpu-rp2350-firmware
    ../src/wpu_crc.c
    ../src/wpu_ring.c
    ../src/wpu_proto.c
    ../src/wpu_board_a2pico2.c
    ../src/wpu_board_cogs.c
)
target_include_directories(wpu-rp2350-firmware PRIVATE ../include)
target_link_libraries(wpu-rp2350-firmware PRIVATE pico_stdlib)

# The slot bus decoder is bench bring-up work: it feeds wpu_proto_feed() from
# PIO/DMA once the GPIO map is probed.  Until then the firmware only answers
# nothing on the wire, by construction.
pico_enable_stdio_usb(wpu-rp2350-firmware 0)
pico_enable_stdio_uart(wpu-rp2350-firmware 1)
