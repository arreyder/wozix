# Open CoGS RP2350 (Pico 2 W, RP2350A) firmware image - Phase 1C.
# Build: make -C firmware/open-cogs rp2350 PICO_SDK_PATH=...
cmake_minimum_required(VERSION 3.13)

if (NOT DEFINED PICO_SDK_PATH AND DEFINED ENV{PICO_SDK_PATH})
    set(PICO_SDK_PATH $ENV{PICO_SDK_PATH})
endif()
if (NOT DEFINED PICO_SDK_PATH OR NOT EXISTS "${PICO_SDK_PATH}/external/pico_sdk_import.cmake")
    message(FATAL_ERROR "COGS-PICO-SKIP: PICO_SDK_PATH not set or invalid")
endif()

set(PICO_PLATFORM rp2350-arm-s CACHE STRING "")
set(PICO_BOARD pico2_w CACHE STRING "")
include(${PICO_SDK_PATH}/external/pico_sdk_import.cmake)
project(open_cogs C CXX ASM)
pico_sdk_init()

set(COGS_ROOT ${CMAKE_CURRENT_LIST_DIR}/../..)
add_executable(open_cogs
    main.c
    cogs_bsp_spi0.c
    cogs_bsp_pio.c
    ${COGS_ROOT}/src/cogs_proto.c
    ${COGS_ROOT}/src/cogs_w5500.c
)
target_include_directories(open_cogs PRIVATE ${CMAKE_CURRENT_LIST_DIR} ${COGS_ROOT}/include)
target_compile_options(open_cogs PRIVATE -Wall -Wextra -Werror)
pico_generate_pio_header(open_cogs ${COGS_ROOT}/pio/cogs_bus.pio)
target_link_libraries(open_cogs pico_stdlib pico_multicore hardware_spi hardware_pio)
pico_enable_stdio_usb(open_cogs 0)
pico_enable_stdio_uart(open_cogs 0)
pico_add_extra_outputs(open_cogs)
