# Brickwright Multi-MCU Hardware Bridges

All Brickwright hardware bridges share the **exact same freestanding, zero-malloc C11 protocol & GATT state machine** in [`esp32-bridges/core/`](../esp32-bridges/core/) (`bw_bridge_ev3.c`, `bw_bridge_nxt.c`, `bw_bridge_rcx.c`, `bw_bridge_pf.c`, `bw_bridge_rf24.c`, `bw_bridge_gatt.c`).

Every BLE target exposes the identical Nordic UART + Control GATT service (`6e400001..6e400004`) so Brickwright on iPadOS, macOS, Windows, Linux, and Android works identically regardless of which microcontroller you flash.

## Supported MCU Targets

| Target | MCU / Radio | Host Link | EV3 / NXT (Classic BT) | RCX + PF 38 kHz IR | Mould King 4.0/6.0 BLE-Adv | SPI `nRF24L01+` / XN297 |
|---|---|---|---|---|---|---|
| **[ESP32](../esp32-bridges/)** | ESP32 / ESP32-C3 / ESP32-S3 | BLE GATT | Yes (ESP32 classic) | Yes (RMT) | Yes (zero extra HW) | Yes (VSPI) |
| **[Raspberry Pi Pico W](pico-w/)** | RP2040 + CYW43439 (BTstack) | BLE GATT | Yes (BTstack RFCOMM) | Yes (PIO / PWM) | Yes (zero extra HW) | Yes (SPI0) |
| **[BBC micro:bit v2](microbit-v2/)** | Nordic nRF52833 | BLE GATT | No (BLE-only radio) | Yes (Pin 0 PWM) | Yes (zero extra HW) | Yes (SPI Pins 13-16) |
| **[Arduino Uno / Nano / Mega](arduino-avr/)** | AVR ATmega328P / ATmega2560 | USB-Serial (115200) | No | Yes (Timer1/2 PWM) | No | Yes (SPI D10-D13 / D50-D53) |

## Cross-Compilation Verification

The shared C11 core compiles with `-std=c11 -Wall -Wextra -Werror -ffreestanding -Os` across all target architectures:

```bash
make -C esp32-bridges cross-check
```
