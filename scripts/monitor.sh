#!/bin/sh
# monitor.sh — เปิด Serial Monitor 115200 ของบอร์ด (ใช้ได้ทั้งบน host และใน Flatpak)
# -----------------------------------------------------------------------------
# เหตุผลที่ต้องมีสคริปต์นี้:
#   ถ้า VS Code เป็น Flatpak จะเห็น /dev/ttyUSB0 แต่เปิดไม่ได้ (sandbox บล็อกอุปกรณ์)
#   สคริปต์นี้จะสลับไปสั่งผ่าน flatpak-spawn --host ให้เอง
#
# ใช้:  ./scripts/monitor.sh [พอร์ต] [baud]
# ออก:  กด Ctrl+C
set -u
PORT=${1:-/dev/ttyUSB0}
BAUD=${2:-115200}
CLI=${ARDUINO_CLI:-$HOME/.local/bin/arduino-cli}

if [ ! -e "$PORT" ]; then
  echo "[ERR] ไม่พบ $PORT — เสียบสาย USB แล้วลองใหม่ (ดูรายการพอร์ต: $CLI board list)"
  exit 1
fi

# ถ้าอยู่ใน Flatpak ให้ส่งคำสั่งออกไปรันบน host
if [ -n "${FLATPAK_ID:-}" ] || [ -e /.flatpak-info ]; then
  echo "[INFO] อยู่ใน Flatpak -> ใช้ flatpak-spawn --host"
  exec flatpak-spawn --host "$CLI" monitor -p "$PORT" --config "baudrate=$BAUD" --timestamp
fi

exec "$CLI" monitor -p "$PORT" --config "baudrate=$BAUD" --timestamp
