# CrispWright Arduino Uno / Nano / Mega Bridge (AVR ATmega328P / ATmega2560)

Turns any classic **Arduino Uno, Nano, or Mega** into a **USB-Serial (115200 baud)** hardware dongle reusing the freestanding, zero-malloc C11 codecs from [`esp32-bridges/core/`](../../esp32-bridges/core/):

- **Dual 38 kHz IR (`uno_ir_dual` / `nano_ir_dual` / `mega_ir_dual`)**: Hardware Timer1 38 kHz PWM carrier + `TSOP4138` receiver for **LEGO RCX** and **Power Functions (PF RC v1.20)**
- **2.4 GHz RF (`uno_nrf24` / `nano_nrf24` / `mega_nrf24`)**: SPI `nRF24L01+` / XN297 transceiver dongle for third-party 2.4 GHz brick receivers

## Wiring

### 38 kHz IR Mode (Timer1 Hardware PWM)

| Signal | Uno / Nano Pin | Mega 2560 Pin | Component |
|---|---|---|---|
| IR TX (38 kHz OC1A) | `D9` | `D11` | 1 kΩ → NPN base (2N2222) → 940 nm IR LED + 100 Ω to `5V` |
| IR RX (2400 8O1) | `D2` | `D2` | `TSOP4138` OUT (VCC → `5V`, GND → `GND`) |

### SPI `nRF24L01+` Mode

> **Important:** Power the `nRF24L01+` from **3.3V** (never 5V) and add a **10 µF capacitor** across `VCC` and `GND`.

| nRF24L01+ Pin | Uno / Nano Pin | Mega 2560 Pin |
|---|---|---|
| `VCC` | `3.3V` | `3.3V` |
| `GND` | `GND` | `GND` |
| `CE` | `D9` | `D49` |
| `CSN` | `D10` | `D53` |
| `SCK` | `D13` | `D52` |
| `MOSI` | `D11` | `D51` |
| `MISO` | `D12` | `D50` |

## Build & Flash

```bash
cd mcu-bridges/arduino-avr
pio run -e uno_ir_dual -t upload
# Other environments: nano_ir_dual, mega_ir_dual, uno_nrf24, nano_nrf24, mega_nrf24
```
