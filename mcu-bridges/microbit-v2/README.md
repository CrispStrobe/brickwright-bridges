# Brickwright BBC micro:bit v2 Bridge (Nordic nRF52833)

Turns a classroom **BBC micro:bit v2** into a Brickwright BLE GATT (`6e400001..6e400004`) hardware bridge reusing the freestanding C11 core in [`esp32-bridges/core/`](../../esp32-bridges/core/):

- **RCX + Power Functions 38 kHz IR** on Edge Ring **Pin 0** (TX) + **Pin 1** (TSOP4138 RX)
- **Mould King 4.0 / 6.0 BLE-Advertising (`0xFFF0`)** with zero external components
- **Optional SPI `nRF24L01+` / XN297** on Edge Connector Pins 13–16 + Pin 8

## Wiring

### 38 kHz IR Mode (`microbit_ir_dual`)

| micro:bit v2 Edge Pin | Signal | Component |
|---|---|---|
| **Pin 0** | IR TX (38 kHz) | 1 kΩ → NPN base (2N2222) → 940 nm IR LED + 100 Ω to `3V` |
| **Pin 1** | IR RX (2400 8O1) | `TSOP4138` OUT (VCC → `3V`, GND → `GND`) |

### SPI `nRF24L01+` Mode (`microbit_rf24_nrf24`)

| micro:bit v2 Edge Pin | nRF24L01+ Pin |
|---|---|
| `3V` | `VCC` (add 10 µF decoupling cap) |
| `GND` | `GND` |
| **Pin 13** | `SCK` |
| **Pin 14** | `MISO` |
| **Pin 15** | `MOSI` |
| **Pin 16** | `CSN` |
| **Pin 8** | `CE` |

## Build & Flash

```bash
cd mcu-bridges/microbit-v2
pio run -e microbit_ir_dual -t upload
# Other environments: microbit_rf24_ble_adv, microbit_rf24_nrf24
```
