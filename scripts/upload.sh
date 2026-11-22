#!/usr/bin/env sh
# upload.sh — อัปโหลดสเก็ตช์ขึ้นบอร์ด
#
# ใช้:
#   ./scripts/upload.sh selftest     [port]   # 01_selftest  (ESP8266)
#   ./scripts/upload.sh calibrate    [port]   # 02_calibrate_hx711 (ESP8266)
#   ./scripts/upload.sh irtest       [port]   # 03_ir_test (ESP8266) — ทดสอบ/ปรับ IR D7
#   ./scripts/upload.sh buzzertest   [port]   # 04_buzzer_test (ESP8266) — หาขั้วบัซเซอร์ D8 / สั่งเงียบ
#   ./scripts/upload.sh medbox       [port]   # esp8266_medbox (ESP8266)
#   ./scripts/upload.sh cam          [port]   # esp32cam_node  (ESP32-CAM ผ่าน FTDI)
#
# ค่าเริ่มต้น port = /dev/ttyUSB0 (override ด้วย PORT=/dev/ttyUSB1)
set -e

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
CLI=${ARDUINO_CLI:-$HOME/.local/bin/arduino-cli}
PORT=${2:-${PORT:-/dev/ttyUSB0}}
FQBN_ESP8266=${FQBN_ESP8266:-esp8266:esp8266:nodemcuv2}
FQBN_ESP32CAM=${FQBN_ESP32CAM:-esp32:esp32:esp32cam}
OUT=${BUILD_DIR:-$ROOT/build}

SKETCH=${1:?ใช้: ./scripts/upload.sh <selftest|calibrate|irtest|buzzertest|medbox|cam> [port]}

case "$SKETCH" in
  selftest)    DIR=firmware/01_selftest;        FQBN=$FQBN_ESP8266;  NAME=01_selftest ;;
  calibrate)   DIR=firmware/02_calibrate_hx711; FQBN=$FQBN_ESP8266;  NAME=02_calibrate ;;
  irtest)      DIR=firmware/03_ir_test;         FQBN=$FQBN_ESP8266;  NAME=03_ir_test ;;
  buzzertest)  DIR=firmware/04_buzzer_test;     FQBN=$FQBN_ESP8266;  NAME=04_buzzer_test ;;
  medbox)      DIR=firmware/esp8266_medbox;     FQBN=$FQBN_ESP8266;  NAME=medbox ;;
  cam)         DIR=firmware/esp32cam_node;      FQBN=$FQBN_ESP32CAM; NAME=esp32cam_node ;;
  *) echo "[ERR] ไม่รู้จักสเก็ตช์ '$SKETCH'"; exit 1 ;;
esac

if [ ! -w "$PORT" ]; then
  echo "[WARN] เขียน $PORT ไม่ได้ — 2 สาเหตุที่พบบ่อย:"
  echo "       1) ผู้ใช้ยังไม่อยู่ในกลุ่ม uucp:  sudo usermod -aG uucp \"$USER\"   (แล้ว logout/login ใหม่)"
  echo "          หรือชั่วคราว: sudo chmod 666 $PORT"
  echo "       2) รันจากใน VS Code ที่เป็น Flatpak (sandbox บล็อก USB) → สั่งจาก terminal เครื่องจริง"
  echo "          หรือ: flatpak-spawn --host \"$CLI\" upload -p $PORT --fqbn <fqbn> --build-path <path> $ROOT/$DIR"
fi

echo "===== upload $NAME -> $PORT ($FQBN) ====="
mkdir -p "$OUT"
"$CLI" compile --fqbn "$FQBN" --build-path "$OUT/$NAME" "$ROOT/$DIR"
"$CLI" upload --fqbn "$FQBN" -p "$PORT" --build-path "$OUT/$NAME" "$ROOT/$DIR"
echo "[OK] อัปโหลด $NAME แล้ว — เปิด Serial Monitor 115200 ได้ด้วย:"
echo "     $CLI monitor -p $PORT -c baudrate=115200"
