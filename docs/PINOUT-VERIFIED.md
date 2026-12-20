# Waveshare ESP32-Touch-LCD-3.5 — Verified Pinout & Hardware Reference

**Board:** Waveshare `ESP32-Touch-LCD-3.5` (Classic ESP32, **NOT** ESP32-S3)
- **SoC:** ESP32-D0WDR2-V3 (dual-core Xtensa LX6 @ 240 MHz)
- **Memory:** 16 MB external NOR Flash + 2 MB stacked PSRAM
- **Display:** 3.5" 320×480 IPS TFT, ST7796S controller (4-wire SPI, IPS inversion ON)
- **Touch:** FT6336U capacitive touch (I2C)
- **Audio Codec:** ES8311 low-power mono/stereo codec + onboard microphone + MX1.25 speaker amp
- **PMIC:** AXP2101 power management & LiPo charger
- **RTC:** PCF85063A real-time clock
- **IO Expander:** TCA9554 8-bit I2C GPIO expander
- **Storage:** MicroSD (TF) card slot (shares SPI2 with LCD)

## Official Verification Sources
- Waveshare Wiki: https://www.waveshare.com/wiki/ESP32-Touch-LCD-3.5
- Official Schematic PDF: https://files.waveshare.com/wiki/ESP32-Touch-LCD-3.5/ESP32-Touch-LCD-3.5_Rev1.1.pdf
- Official GitHub Demo Repo: https://github.com/waveshareteam/ESP32-Touch-LCD-3.5
  - `examples/factory/components/esp32_touch_lcd_3_5/include/bsp/esp32_touch_lcd_3_5.h`
  - `examples/factory/components/esp32_touch_lcd_3_5/bsp_board.cpp`
  - `examples/arduino/examples/04_es8311_example/04_es8311_example.ino`
  - `examples/arduino/examples/08_gfx_helloworld/08_gfx_helloworld.ino`
  - `examples/arduino/examples/09_lvgl_basic/09_lvgl_basic.ino`

## Verified Pinout Table

### 1. Shared I2C Bus (`I2C_NUM_0`, 400 kHz)
| Signal | ESP32 GPIO | Notes |
|---|---|---|
| `I2C_SDA` | **GPIO 21** | Shared by TCA9554, AXP2101, PCF85063, FT6336, ES8311 |
| `I2C_SCL` | **GPIO 22** | Shared serial clock |

#### I2C Device Addresses
| Device | 7-bit I2C Address | Function |
|---|---|---|
| **ES8311** | `0x18` (`ES8311_ADDRRES_0`) | Audio codec (speaker DAC + mic ADC) |
| **TCA9554** | `0x20` | 8-bit IO expander (LCD_RST, TOUCH_RST, PA_EN) |
| **AXP2101** | `0x34` | Power management & battery charger (`IRQ = GPIO 35`) |
| **FT6336U** | `0x38` | Capacitive touch controller (`INT = GPIO 37`) |
| **PCF85063A** | `0x51` | Real-time clock |

### 2. TCA9554 IO Expander (`0x20`) Bit Map
| Expander Pin | Signal | Direction | Behavior |
|---|---|---|---|
| **EXIO0 (bit 0)** | `LCD_RST` | OUTPUT | Active-low reset: HIGH → LOW (10–100 ms) → HIGH (100–200 ms) |
| **EXIO1 (bit 1)** | `TOUCH_RST` | OUTPUT | Active-low reset: HIGH → LOW (10–100 ms) → HIGH (100–200 ms) |
| **EXIO2 (bit 2)** | `AUDIO_PA_EN` | OUTPUT | **HIGH = Speaker power amplifier ON**, LOW = amp muted |

### 3. ST7796S 3.5" LCD (SPI2 / VSPI — shared with MicroSD)
| Signal | ESP32 GPIO | Notes |
|---|---|---|
| `LCD_SCLK` | **GPIO 18** | Shared SPI clock |
| `LCD_MISO` | **GPIO 19** | Shared SPI MISO (used by SD card) |
| `LCD_MOSI` | **GPIO 23** | Shared SPI MOSI |
| `LCD_DC` | **GPIO 27** | Data / Command select |
| `LCD_CS` | **GPIO 5** | LCD chip select (active low) |
| `LCD_RST` | **TCA9554 EXIO0** | No dedicated MCU GPIO (`NC`) |
| `LCD_BL` | **GPIO 25** | Backlight PWM control (active HIGH) |

### 4. MicroSD Card (Shared SPI2 / VSPI)
| Signal | ESP32 GPIO | Notes |
|---|---|---|
| `SD_SCLK` | **GPIO 18** | Shared with LCD |
| `SD_MISO` | **GPIO 19** | Shared with LCD |
| `SD_MOSI` | **GPIO 23** | Shared with LCD |
| `SD_CS` | **GPIO 15** | Dedicated SD chip select (active low; pull HIGH before LCD init) |

### 5. ES8311 Audio Codec (I2S0 — NO MCLK pin!)
| Signal | ESP32 GPIO | Notes |
|---|---|---|
| `I2S_MCLK` | **NC (-1)** | **CRITICAL:** Board has no MCLK trace; ES8311 derives internal MCLK from `BCLK` (`mclk_from_mclk_pin = false`) |
| `I2S_BCLK` | **GPIO 2** | Bit clock (at 16 kHz × 32-bit × 2 ch = **1.024 MHz**, exact ES8311 coeff match) |
| `I2S_LRCLK` | **GPIO 4** | Word select (L/R clock) |
| `I2S_DOUT` | **GPIO 12** | MCU → ES8311 playback data |
| `I2S_DIN` | **GPIO 34** | ES8311 → MCU microphone data (input-only GPIO) |
| `AUDIO_PA_EN` | **TCA9554 EXIO2** | Must be driven HIGH for speaker output |

### 6. Touch, Buttons & PMIC Interrupts
| Signal | ESP32 GPIO | Notes |
|---|---|---|
| `TOUCH_INT` | **GPIO 37** | Input-only GPIO |
| `TOUCH_RST` | **TCA9554 EXIO1** | No dedicated MCU GPIO (`NC`) |
| `PMU_IRQ` | **GPIO 35** | AXP2101 interrupt (input-only) |
| `BTN_BOOT` | **GPIO 0** | Side BOOT button (active-low) |
| `BTN_PWR` | **GPIO 36** | Side PWR button SYS_OUT (active-high, input-only) |

### 7. AXP2101 Power Rails (Verified from `bsp_board.cpp`)
- `VBUS`: 4.36 V min, 1500 mA limit
- `DC1`: 3300 mV, `DC2`: 1000 mV, `DC3`: 3300 mV, `DC4`: 1000 mV, `DC5`: 3300 mV
- `ALDO1..4`: 3300 mV (enabled)
- `BLDO1`: 1500 mV, `BLDO2`: 2800 mV (enabled)
- `CPUSLDO`: 1000 mV, `DLDO1`: 3300 mV (enabled)
