#!/usr/bin/env sh
# build_all.sh — คอมไพล์ทุกสเก็ตช์ในโปรเจกต์ (ESP8266 + ESP32-CAM)
#
# ใช้:
#   ./scripts/build_all.sh            # คอมไพล์ทั้งหมด
#   ./scripts/build_all.sh esp8266    # เฉพาะสเก็ตช์ของ ESP8266
#   ./scripts/build_all.sh esp32      # เฉพาะ ESP32-CAM
#
# ต้องมี: arduino-cli + core esp8266:esp8266 + (ถ้าคอมไพล์ cam) core esp32:esp32
set -e

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
CLI=${ARDUINO_CLI:-$HOME/.local/bin/arduino-cli}
OUT=${BUILD_DIR:-$ROOT/build}
FQBN_ESP8266=${FQBN_ESP8266:-esp8266:esp8266:nodemcuv2}
FQBN_ESP32CAM=${FQBN_ESP32CAM:-esp32:esp32:esp32cam}
TARGET=${1:-all}

if [ ! -x "$CLI" ]; then
  echo "[ERR] ไม่พบ arduino-cli ที่ $CLI (ตั้ง ARDUINO_CLI=/path/to/arduino-cli)"
  exit 1
fi

mkdir -p "$OUT"

build_one() {
  name=$1
  dir=$2
  fqbn=$3
  echo "===== [$name] $fqbn ====="
  "$CLI" compile --fqbn "$fqbn" --build-path "$OUT/$name" "$ROOT/$dir"
  echo "[OK] $name"
  echo
}

case "$TARGET" in
  esp8266|all)
    build_one 01_selftest       firmware/01_selftest          "$FQBN_ESP8266"
    build_one 02_calibrate      firmware/02_calibrate_hx711   "$FQBN_ESP8266"
    build_one 03_ir_test        firmware/03_ir_test           "$FQBN_ESP8266"
    build_one 04_buzzer_test    firmware/04_buzzer_test       "$FQBN_ESP8266"
    build_one medbox            firmware/esp8266_medbox       "$FQBN_ESP8266"
    ;;
esac

case "$TARGET" in
  esp32|all)
    build_one esp32cam_node     firmware/esp32cam_node        "$FQBN_ESP32CAM"
    ;;
esac

echo "เสร็จทั้งหมด -> $OUT"
