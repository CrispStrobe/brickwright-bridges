# CrispWright Raspberry Pi Pico W Bridge (RP2040 + CYW43439)

Turns a **$6 Raspberry Pi Pico W** into a universal CrispWright BLE bridge reusing the exact freestanding C11 core from [`esp32-bridges/core/`](../../esp32-bridges/core/):

- **EV3 / NXT**: Dual-mode CYW43439 BTstack (BLE NUS GATT `6e400001..6e400004` ↔ Classic Bluetooth RFCOMM SPP)
- **RCX + Power Functions**: 38 kHz IR carrier on `GP15` + `TSOP4138` receiver on `GP16`
- **Mould King 4.0 / 6.0**: BLE-Advertising (`0xFFF0`) with zero external hardware
- **nRF24L01+ / XN297**: SPI0 2.4 GHz GFSK transceiver

## Wiring

### 38 kHz IR Mode (`pico_w_ir_dual`)

| Pico W Pin | Signal | Component |
|---|---|---|
| `GP15` (Pin 20) | IR TX (38 kHz PWM) | 1 kΩ → NPN base (2N2222) → 940 nm IR LED + 100 Ω to `3V3` |
| `GP16` (Pin 21) | IR RX (2400 8O1) | `TSOP4138` OUT (VCC → `3V3`, GND → `GND`) |

### SPI `nRF24L01+` Mode (`pico_w_rf24_nrf24`)

| Pico W Pin | nRF24L01+ Pin |
|---|---|
| `3V3` (Pin 36) | `VCC` (add 10 µF decoupling cap) |
| `GND` (Pin 38) | `GND` |
| `GP17` (Pin 22) | `CSN` |
| `GP18` (Pin 24) | `SCK` |
| `GP19` (Pin 25) | `MOSI` |
| `GP16` (Pin 21) | `MISO` |
| `GP20` (Pin 26) | `CE` |

## Build & Flash

### PlatformIO (Arduino-Pico / `earlephilhower`)

```bash
cd mcu-bridges/pico-w
pio run -e pico_w_ir_dual -t upload
# Other environments: pico_w_ev3, pico_w_nxt, pico_w_rf24_ble_adv, pico_w_rf24_nrf24
```

### Pico SDK (CMake)

```bash
cd mcu-bridges/pico-w
cmake -B build -DPICO_BOARD=pico_w -DBW_BRIDGE_MODE=BW_MODE_IR_DUAL
cmake --build build
# Copy build/brickwright_pico_w_bridge.uf2 to the RPI-RP2 USB drive
```
