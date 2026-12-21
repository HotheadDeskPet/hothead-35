# Hothead v1.0 — Flashing & Setup Guide
**Target Board:** Waveshare **ESP32-Touch-LCD-3.5** (Classic ESP32, 16 MB Flash, 2 MB PSRAM)

## 1. Flash in Chrome (Zero Software Install)
1. Plug your **Waveshare ESP32-Touch-LCD-3.5** into your Windows/Mac PC using a USB-C **data** cable.
2. Open Chrome or Edge and go to: **https://espressif.github.io/esptool-js/**
3. Click **Connect** and select the ESP32 USB-Serial COM port.
   - *Tip:* If it doesn't enter bootloader automatically, hold the side **BOOT** button, tap **RESET**, then release **BOOT**.
4. Under **Flash Address**, enter: `0x0`
5. Click **Choose File** and select: `Hothead-35-Public-v1.0.0.factory.bin`
6. Click **Program**.
   - *Note:* Because this single image includes both the firmware AND all 90+ baked-in offline voice clips in LittleFS (~16 MB image), flashing takes ~2–3 minutes at 921600 baud.
7. When it says **Leaving... Hard resetting via RTS pin**, tap the side **RESET** button (or unplug/replug USB-C). Hothead wakes up immediately — **no SD card and no Wi-Fi required!**

## 2. How to Mess With Hothead (100% Offline)
- **Poke his eyes** → He squints `> <` and yells at you (+22% Rage).
- **Poke his face/cheeks** → Annoyed snap-back (+14% Rage).
- **ROAST ME** → Fires a random roast (+18% Rage).
- **TELL 'EM OFF** → Tells whoever's standing near your desk to beat it (+20% Rage).
- **Make loud noise** → Onboard ES8311 mic catches clapping/yelling and he snaps at you to quiet down (toggleable & adjustable in **SETUP & VOL**).
- **Hit 100% Rage** → Full **NUCLEAR MELTDOWN** with screen shake, flashing crimson border, rising fire puffs, and a full meltdown rant!

## 3. Optional: Wi-Fi Setup & Hold-to-Talk AI Mode
1. Tap **SETUP & VOL** on the bottom right of Hothead's screen.
2. Tap **START SETUP AP**.
3. On your phone or laptop, join the open Wi-Fi network: **`Hothead-Setup`**
4. Open a browser to: **`http://192.168.4.1`**
5. Enter:
   - Your **2.4 GHz Wi-Fi SSID & Password**
   - **AI API Base URL** (e.g., `https://api.openai.com/v1` or `https://api.x.ai/v1`)
   - **API Key** (`sk-...` or `xai-...`)
   - **Chat Model** (e.g., `gpt-4o-mini`) & **TTS Voice** (e.g., `onyx` or `ash`)
6. Hit **SAVE & RECONNECT**. Once connected, hold **HOLD TO TALK** on screen, talk trash for up to 6 seconds, and release — Hothead listens, cooks up a custom comeback, and yells it back with real-time lip-sync!

## 4. Optional: Drop Your Own Custom Voice Clips on MicroSD
You don't need an SD card at all, **but** if you insert a FAT32 MicroSD card with WAV files inside:
- `SD:/hothead/roast/`
- `SD:/hothead/tell_off/`
- `SD:/hothead/poke_eye/`
- `SD:/hothead/poke_face/`
- `SD:/hothead/noise_interrupt/`
- `SD:/hothead/meltdown/`
- `SD:/hothead/boot_wake/`

Hothead automatically indexes them on boot alongside the built-in clips (supports 16-bit PCM WAV or IMA-ADPCM WAV at 8–48 kHz). You can also drop a `SD:/hothead/config.json` file to pre-load Wi-Fi/API settings.

## Voice Pack
The 90 offline lines baked into this image are spoken by a custom ElevenLabs voice. They are stored as 16 kHz mono IMA-ADPCM WAVs in the internal LittleFS partition, so they play with no SD card and no internet.

The offline lines are R-rated adult comedy: real cursing, sarcasm, and dirty shop-floor humor. No slurs.

Hold-to-Talk is separate and optional. The baked-in clips do not need an API key. For live talk-back, open the setup page and enter either an OpenAI-compatible key or an xAI key. The firmware sends your recording to speech-to-text, asks the chat model for a short angry comeback, then asks text-to-speech for the reply audio. ElevenLabs is not called live by the device; the custom voice is baked into the offline clips only. To use a different live voice, set the TTS voice name on the setup page (defaults to `onyx`).
