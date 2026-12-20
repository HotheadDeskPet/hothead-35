#!/usr/bin/env bash
set -euo pipefail
PROJ="$(cd "$(dirname "$0")/.." && pwd)"
PIO="${PIO:-pio}"
PY="${PYTHON:-python3}"
BUILD="${PROJ}/.pio/build/hothead_35"
OUT_BIN="${PROJ}/release/Hothead-35-Public-v1.0.0.factory.bin"
OUT_APP="${PROJ}/release/Hothead-35-Public-v1.0.0-app.bin"

mkdir -p "${PROJ}/release"
cd "$PROJ"
echo "[1/4] Building firmware..."
"$PIO" run

echo "[2/4] Building LittleFS image (11.375 MB @ 0x490000)..."
"$PIO" run -t buildfs

echo "[3/4] Copying raw OTA app binary -> $OUT_APP"
cp "$BUILD/firmware.bin" "$OUT_APP"

echo "[4/4] Merging dual-OTA factory image -> $OUT_BIN"
BOOT_APP0=$(find ~/.platformio/packages/framework-arduinoespressif32 -name "boot_app0.bin" | head -n 1)
ESPTOOL=$(find ~/.platformio/packages/tool-esptoolpy -name "esptool.py" | head -n 1)

"$PY" "$ESPTOOL" --chip esp32 merge_bin -o "$OUT_BIN" \
  --flash_mode qio --flash_freq 80m --flash_size 16MB \
  0x1000   "$BUILD/bootloader.bin" \
  0x8000   "$BUILD/partitions.bin" \
  0xe000   "$BOOT_APP0" \
  0x10000  "$BUILD/firmware.bin" \
  0x490000 "$BUILD/littlefs.bin"

SIZE=$(stat -c%s "$OUT_BIN")
echo "Merged factory binary size: $SIZE bytes (max 16777216)"
if [ "$SIZE" -gt 16777216 ]; then
  echo "ERROR: Factory binary exceeds 16 MB!"
  exit 1
fi
ls -lh "$OUT_BIN" "$OUT_APP"
md5sum "$OUT_BIN" "$OUT_APP"
