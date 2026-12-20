#pragma once
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

// ============================================================================
// Waveshare ESP32-Touch-LCD-3.5 (Classic ESP32-D0WDR2-V3, 16MB Flash, 2MB PSRAM)
// Verified against official Waveshare GitHub repo & Rev 1.1 Schematic
// ============================================================================

// Shared I2C Bus (400 kHz)
#define PIN_I2C_SDA       21
#define PIN_I2C_SCL       22

// I2C 7-bit Addresses
#define I2C_ADDR_ES8311   0x18
#define I2C_ADDR_TCA9554  0x20
#define I2C_ADDR_AXP2101  0x34
#define I2C_ADDR_FT6336   0x38
#define I2C_ADDR_PCF85063 0x51

// TCA9554 IO Expander Bits
#define EXIO_LCD_RST      0
#define EXIO_TOUCH_RST    1
#define EXIO_AUDIO_PA_EN  2

// ST7796S 3.5" IPS LCD (SPI2 / VSPI — shared with MicroSD)
#define PIN_SPI_SCLK      18
#define PIN_SPI_MISO      19
#define PIN_SPI_MOSI      23
#define PIN_LCD_DC        27
#define PIN_LCD_CS        5
#define PIN_LCD_BL        25

// MicroSD Card (shared SPI2 / VSPI)
#define PIN_SD_CS         15

// Touch & PMIC & Side Buttons
#define PIN_TOUCH_INT     37
#define PIN_PMU_IRQ       35
#define PIN_BTN_BOOT      0
#define PIN_BTN_PWR       36

// ES8311 Audio Codec (I2S0 — NO MCLK pin; BCLK clocks ES8311)
#define PIN_I2S_MCLK      -1
#define PIN_I2S_BCLK      2
#define PIN_I2S_LRCLK     4
#define PIN_I2S_DOUT      12
#define PIN_I2S_DIN       34

// Landscape display dimensions
#define SCREEN_W          480
#define SCREEN_H          320

// Shared SPI2 mutex (guards ST7796 LCD flushes vs SD card reads)
extern SemaphoreHandle_t g_spiMutex;
extern bool g_sdMounted;
extern bool g_littleFsMounted;
