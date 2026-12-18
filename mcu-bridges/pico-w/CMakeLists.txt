cmake_minimum_required(VERSION 3.13)

# Brickwright Raspberry Pi Pico W Bridge (Pico SDK + CYW43439 BTstack)
# Build with:
#   cmake -B build -DPICO_BOARD=pico_w -DBW_BRIDGE_MODE=BW_MODE_IR_DUAL
#   cmake --build build

set(PICO_BOARD pico_w CACHE STRING "Board type")
include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)

project(brickwright_pico_w_bridge C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

set(BW_BRIDGE_MODE "BW_MODE_IR_DUAL" CACHE STRING "Bridge mode enum (BW_MODE_EV3, BW_MODE_NXT, BW_MODE_IR_DUAL, BW_MODE_RF24_BLE_ADV, BW_MODE_RF24_NRF24)")
set(BW_CORE_DIR "${CMAKE_CURRENT_LIST_DIR}/../../esp32-bridges/core")

add_executable(brickwright_pico_w_bridge
    src/main.cpp
    ${BW_CORE_DIR}/bw_bridge_ev3.c
    ${BW_CORE_DIR}/bw_bridge_nxt.c
    ${BW_CORE_DIR}/bw_bridge_pf.c
    ${BW_CORE_DIR}/bw_bridge_rcx.c
    ${BW_CORE_DIR}/bw_bridge_rf24.c
    ${BW_CORE_DIR}/bw_bridge_gatt.c
)

target_include_directories(brickwright_pico_w_bridge PRIVATE
    ${BW_CORE_DIR}
    ${CMAKE_CURRENT_LIST_DIR}/src
)

target_compile_definitions(brickwright_pico_w_bridge PRIVATE
    BW_TARGET_PICO_W=1
    BW_BRIDGE_MODE=${BW_BRIDGE_MODE}
    CYW43_ENABLE_BLUETOOTH=1
)

target_link_libraries(brickwright_pico_w_bridge
    pico_stdlib
    pico_cyw43_arch_none
    pico_btstack_ble
    pico_btstack_classic
    pico_btstack_cyw43
    hardware_pio
    hardware_pwm
    hardware_spi
)

pico_enable_stdio_usb(brickwright_pico_w_bridge 1)
pico_enable_stdio_uart(brickwright_pico_w_bridge 0)
pico_add_extra_outputs(brickwright_pico_w_bridge)
