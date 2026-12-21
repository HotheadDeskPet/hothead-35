# Hothead 3.5 Desk Pet

Hothead 3.5 is an open-source talking desk pet for the **Waveshare ESP32-Touch-LCD-3.5**.
Hothead is a grumpy spark-plug mascot who roasts you when you poke him, and he shares the screen
with three roster friends: **Chill Guy**, **Hipster** and **Grumpy**.

Public release **v1.0.0**. Licensed under the GNU GPL v3 (see [LICENSE](LICENSE)).

### Demo Video & 1-Click Web Flasher

[![Watch the Hothead 3.5 Demo on YouTube](https://img.youtube.com/vi/heAG9qKhiqo/hqdefault.jpg)](https://www.youtube.com/watch?v=heAG9qKhiqo)

- **Watch demo:** [Hothead 3.5 Desk Pet on YouTube](https://www.youtube.com/watch?v=heAG9qKhiqo)
- **Install over USB-C (Chrome/Edge):** [1-Click Web Flasher](https://hotheaddeskpet.github.io/hothead-35/)

## Hardware

| Part | Details |
|---|---|
| Board | Waveshare **ESP32-Touch-LCD-3.5** (classic ESP32, **not** the ESP32-S3 version) |
| SoC / memory | ESP32-D0WDR2-V3, 16 MB flash, 2 MB PSRAM |
| Display | 3.5" 320x480 IPS, ST7796S, SPI (shown landscape, 480x320) |
| Touch | FT6336U capacitive (I2C) |
| Audio | ES8311 codec, onboard microphone, speaker output |
| Power | AXP2101 PMIC with LiPo charging, battery connector |
| Other | PCF85063 RTC, TCA9554 IO expander, MicroSD slot |

The verified pinout is in [docs/PINOUT-VERIFIED.md](docs/PINOUT-VERIFIED.md).

## Features

- **Hothead face**: animated eyes, mouth lip-sync, rage meter, steam and meltdown at 100% rage.
- **Touch reactions**: poke eyes, poke face, ROAST ME, TELL 'EM OFF, and mic noise heckles.
- **4-character roster**: Hothead, Chill Guy, Hipster, Grumpy (ROSTER button).
- **3-round fight mode**: all 6 matchups, HP bars, bell, SMACK buttons, K.O. finish.
- **5 pranks**: Water Gun, Air Horn, Wrench Bonk, Splat, Cap Flip, each with a sound effect and reaction line.
- **Screaming insult alarm**: scheduled alarm with SNOOZE 5M and dismiss, any roster character can shout.
- **Screensavers** (after idle timeout):
  1. Hothead 3.5 Neon Sign
  2. Stealth Desk Clock
  3. Bouncing Logo (DVD style)
  4. Shop Sparks / Garage Matrix
  5. Custom slideshow from SD:/screensaver/*.rgb565
- **Clock and weather**: RTC-backed clock, NTP sync over Wi-Fi, Open-Meteo weather for a location you set yourself.
- **Mini-games**: arcade with Whack-a-Spark and Hothead 21.
- **Wi-Fi web remote**: switch characters, start fights, trigger pranks, test the alarm, change settings, upload screensaver images, and update firmware over Wi-Fi (OTA).
- **Optional Hold-to-Talk AI**: needs your own OpenAI-compatible or xAI API key.
- **Real-world alerts** (optional): 3D-printer status on the local network, weather alerts, market moves.

## Build and flash (PlatformIO)

Requirements: [PlatformIO Core](https://platformio.org/install/cli) (pip install platformio).

```bash
cd hothead-35-public

# 1. Build the firmware
pio run

# 2. Build the LittleFS image with the built-in Hothead voice clips
pio run -t buildfs

# 3. Flash firmware + voice clips over USB-C
pio run -t upload
pio run -t uploadfs
```

Or build both release images at once:

```bash
./scripts/package_factory.sh
# -> release/Hothead-35-Public-v1.0.0-app.bin      (OTA update file, upload from the web remote)
# -> release/Hothead-35-Public-v1.0.0.factory.bin  (full image incl. voice clips, flash at 0x0)
```

Easiest install: open the 1-Click Web Flasher at <https://hotheaddeskpet.github.io/hothead-35/> in desktop
Chrome or Edge and click **Install Hothead 3.5**.

Manual browser flashing: open <https://espressif.github.io/esptool-js/>, connect, and write
release/Hothead-35-Public-v1.0.0.factory.bin at address 0x0.

Later updates can be sent over Wi-Fi: open the web remote, **Settings -> Firmware Update (Wi-Fi OTA)**,
and upload the -app.bin file (not the factory file).

### Partition layout (16 MB)

| Name | Offset | Size |
|---|---|---|
| app0 / app1 (OTA) | 0x10000 / 0x250000 | 0x240000 each |
| LittleFS (voice clips) | 0x490000 | 0xB60000 |

## First setup

1. Tap **SETUP** on the screen, then **START SETUP AP**.
2. Join the Wi-Fi network Hothead-Setup and open <http://192.168.4.1>.
3. Enter your 2.4 GHz Wi-Fi name and password, then save.
4. After it joins your network, open the IP address shown on the setup screen to use the web remote.
5. Optional: in **Settings**, enter **Weather Latitude**, **Weather Longitude** and a **Weather Place Label**.
   No location is built in; until you set one, the weather screen says "NO LOCATION SET".

The clock uses US Eastern time (with daylight saving) by default.

## SD card layout

Use a FAT32 MicroSD card. Download `Hothead-35-Public-v1.0.0-SD-Pack.zip` from the
[v1.0.0 release](https://github.com/HotheadDeskPet/hothead-35/releases/tag/v1.0.0) and unzip it
**directly to the root** of the card. The zip is flat (no top-level folder), so the card ends up like this.
If you use the repo instead, copy the contents of the [sd_card/](sd_card/) folder to the root of the card.

```text
SD:/
├── chill/            Chill Guy voice clips + captions.txt
├── hipster/          Hipster voice clips + captions.txt
├── grumpy/           Grumpy voice clips + captions.txt
├── fights/           Hothead vs Chill Guy fight clips + manifest.txt
├── fights_v16/       the other 5 fight matchups + manifest.txt
├── ui/               character sprites (chill_*, hipster_*, grumpy_* .rgb565)
├── hothead/          optional extra Hothead clips and config.json
└── screensaver/      optional slideshow images (*.rgb565, 480x320, 2 bytes/pixel, big-endian)
```

Voice clips are WAV (16-bit PCM or IMA-ADPCM). Each captions.txt line is path|CAPTION TEXT.
Without an SD card Hothead still works with his built-in clips; the other characters show
"INSERT SD CARD FOR ... PACK".

## Content note

The built-in Hothead lines are R-rated adult comedy (cursing, sarcasm). No slurs.

## License

GNU General Public License v3.0. Bundled libraries keep their own licenses:
GFX Library for Arduino, TCA9554 (MIT), XPowersLib (MIT), es8311.
