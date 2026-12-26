cmake_minimum_required(VERSION 3.13)

#####################################################################################################################
# User configurable values
#

# Debug builds' console (log output and single-key commands); release builds have none.
#   usb:  the Pico's own USB port, as a USB serial (CDC) device. picotool can also reboot it into BOOTSEL.
#   uart: UART0, GP0 TX / GP1 RX, 115200 baud, through a USB-serial adapter.
set(DEBUG_STDIO "usb" CACHE STRING "Debug console: usb or uart")

#####################################################################################################################
# Build configuration
#

# SDK and tool locations come from CMakePresets.json (installed by setup-pico.ps1)

set(PICO_BOARD "pico_w") # Bluetooth needs the CYW43 radio of the Pico W

include (pico_sdk_import.cmake)

project (audio_switch C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

include (version.cmake)

if(CMAKE_BUILD_TYPE_TOLOWER STREQUAL "debug")
    set(AUDIO_SWITCH_DEBUG ON)
else()
    set(AUDIO_SWITCH_DEBUG OFF)
endif()

if (AUDIO_SWITCH_DEBUG)
    set(target_name audio-switch)
else()
    set(target_name "audio-switch.${VERSION_STRING}")
endif()

add_executable(${target_name})

target_sources(${target_name} PRIVATE
    src/main.cpp
    src/globals.cpp
    src/logger.cpp
    src/led.cpp
    src/power_ctrl.cpp
    src/button.cpp
    src/bootsel_button.cpp
    src/audio/audio_out.cpp
    src/bt/bt.cpp
)

pico_generate_pio_header(${target_name} ${CMAKE_CURRENT_LIST_DIR}/src/audio/i2s_out.pio)

# src/bt: btstack_config.h, which BTstack includes by name
target_include_directories(${target_name} PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src
    ${CMAKE_CURRENT_LIST_DIR}/src/bt
)

# print memory usage, enable all warnings
target_link_options(${target_name} PRIVATE
    -Xlinker
    --print-memory-usage
)

target_compile_options(${target_name} PRIVATE
    -Wall
    -Wextra
    -Wno-unused-parameter
    -Wno-empty-body # dbg_print() is empty in release builds
    -Wno-missing-field-initializers
)

target_compile_definitions(${target_name} PRIVATE
    USE_PICO_W # led.cpp: the LED is on the CYW43
    PRODUCT_STRING=\"audio-switch\"
    VERSION_STRING=\"${VERSION_STRING}\"
)

if(AUDIO_SWITCH_DEBUG)
    target_compile_definitions(${target_name} PRIVATE USE_DEBUG_CONSOLE)
    if(DEBUG_STDIO STREQUAL "uart")
        target_compile_definitions(${target_name} PRIVATE USE_STDIO_UART)
        pico_enable_stdio_uart(${target_name} 1)
        pico_enable_stdio_usb(${target_name} 0)
    elseif(DEBUG_STDIO STREQUAL "usb")
        # Wait up to 2 s at boot for a terminal to open the port, so the startup log isn't lost
        target_compile_definitions(${target_name} PRIVATE PICO_STDIO_USB_CONNECT_WAIT_TIMEOUT_MS=2000)
        pico_enable_stdio_uart(${target_name} 0)
        pico_enable_stdio_usb(${target_name} 1)
    else()
        message(FATAL_ERROR "DEBUG_STDIO must be usb or uart, not '${DEBUG_STDIO}'")
    endif()
    message(STATUS "Debug console: ${DEBUG_STDIO}")
else()
    pico_enable_stdio_uart(${target_name} 0)
    pico_enable_stdio_usb(${target_name} 0)
endif()

target_link_libraries(${target_name} PRIVATE
    pico_stdlib
    pico_multicore
    pico_util
    hardware_pio
    hardware_dma
    hardware_clocks
    pico_btstack_classic                # A2DP, AVDTP, AVRCP, SDP
    pico_btstack_sbc_decoder            # SBC, the mandatory A2DP codec
    pico_btstack_cyw43                  # BTstack on the CYW43 radio, link keys kept in flash
    pico_cyw43_arch_none
    pico_btstack_run_loop_async_context
)

set_target_properties(${target_name} PROPERTIES LINK_FLAGS -s) # Strip all builds

# create map/bin/hex/uf2 file etc.
pico_add_extra_outputs(${target_name})
