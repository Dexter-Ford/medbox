#!/usr/bin/env bash
# install_toolchain.sh — ติดตั้ง toolchain ทั้งหมดของโปรเจกต์ใหม่ได้ในคำสั่งเดียว
#
#   ./scripts/install_toolchain.sh
#
# ติดตั้งลง home ของผู้ใช้ (ไม่ต้อง sudo):
#   ~/.local/bin/arduino-cli            arduino-cli (ถ้ายังไม่มี)
#   ~/.arduino15/packages/...           core esp8266 3.1.2 + core esp32 3.3.12
#   ~/Arduino/libraries/...             HX711, RTClib, SSD1306, GFX, ArduinoJson, esp32-camera
#   ~/.local/node                       Node.js LTS (รัน backend)
#
# ปลอดภัยที่จะรันซ้ำ (จะข้ามของที่ติดตั้งแล้ว)
set -euo pipefail

CLI_DIR="$HOME/.local/bin"
CLI="$CLI_DIR/arduino-cli"
LIB_DIR="$HOME/Arduino/libraries"
export PATH="$CLI_DIR:$PATH"

ESP8266_CORE=${ESP8266_CORE:-esp8266:esp8266@3.1.2}
ESP32_CORE=${ESP32_CORE:-esp32:esp32@3.3.12}
NODE_VERSION=${NODE_VERSION:-v26.13.1}

step() { printf '\n===== %s =====\n' "$1"; }

step "1/6 arduino-cli"
if [ -x "$CLI" ]; then
  echo "มีแล้ว: $("$CLI" version)"
else
  mkdir -p "$CLI_DIR" "$HOME/.local/tmp"
  echo "ดาวน์โหลด arduino-cli..."
  curl -fsSL --retry 3 -o "$HOME/.local/tmp/arduino-cli.tar.gz" \
    https://downloads.arduino.cc/arduino-cli/arduino-cli_latest_Linux_64bit.tar.gz
  tar -xzf "$HOME/.local/tmp/arduino-cli.tar.gz" -C "$CLI_DIR" arduino-cli
  chmod +x "$CLI"
  echo "ติดตั้งแล้ว: $("$CLI" version)"
fi

step "2/6 ตั้งค่า board manager URL"
if [ ! -f "$HOME/.arduino15/arduino-cli.yaml" ]; then
  "$CLI" config init
fi
"$CLI" config add board_manager.additional_urls \
  https://arduino.esp8266.com/stable/package_esp8266com_index.json \
  https://espressif.github.io/arduino-esp32/package_esp32_index.json || true
"$CLI" config set library.enable_unsafe_install true
"$CLI" core update-index

step "3/6 ติดตั้ง core"
"$CLI" core install "$ESP8266_CORE"
"$CLI" core install "$ESP32_CORE"

step "4/6 ติดตั้งไลบรารี"
"$CLI" lib install "HX711" "RTClib" "Adafruit SSD1306" "Adafruit GFX Library" "ArduinoJson"

step "5/6 ติดตั้ง esp32-camera (ต้องโคลนเอง เพราะไม่อยู่ใน Library Manager)"
if [ -f "$LIB_DIR/esp32-camera/library.properties" ]; then
  echo "มีแล้ว: $LIB_DIR/esp32-camera"
else
  mkdir -p "$LIB_DIR"
  rm -rf /tmp/esp32-camera
  git clone --depth 1 https://github.com/espressif/esp32-camera.git /tmp/esp32-camera
  rm -rf "$LIB_DIR/esp32-camera"
  cp -r /tmp/esp32-camera "$LIB_DIR/esp32-camera"
  rm -rf "$LIB_DIR/esp32-camera/.git"
  cat > "$LIB_DIR/esp32-camera/library.properties" <<'EOF'
name=esp32-camera
version=2.1.0-git
author=Espressif Systems
maintainer=Espressif Systems
sentence=Camera driver for ESP32 (OV2640/OV3660/OV5640/GC*)
paragraph=ESP32 camera driver used by AI-Thinker ESP32-CAM; installed manually because it is not in the Arduino Library Manager index.
category=Device Control
url=https://github.com/espressif/esp32-camera
architectures=esp32
includes=esp_camera.h
EOF
  echo "ติดตั้งแล้ว: $LIB_DIR/esp32-camera"
fi

step "6/6 Node.js LTS (สำหรับ backend)"
if [ -x "$HOME/.local/node/bin/node" ]; then
  echo "มีแล้ว: $("$HOME/.local/node/bin/node" -v)"
else
  mkdir -p "$HOME/.local/node" "$HOME/.local/tmp"
  echo "ดาวน์โหลด Node $NODE_VERSION..."
  curl -fsSL --retry 3 -o "$HOME/.local/tmp/node.tar.xz" \
    "https://nodejs.org/dist/$NODE_VERSION/node-$NODE_VERSION-linux-x64.tar.xz"
  tar -xJf "$HOME/.local/tmp/node.tar.xz" -C "$HOME/.local/node" --strip-components=1
  ln -sf "$HOME/.local/node/bin/node" "$CLI_DIR/node"
  ln -sf "$HOME/.local/node/bin/npm" "$CLI_DIR/npm"
  ln -sf "$HOME/.local/node/bin/npx" "$CLI_DIR/npx"
  echo "ติดตั้งแล้ว: node $("$HOME/.local/node/bin/node" -v)"
fi

step "เสร็จแล้ว"
echo "arduino-cli : $("$CLI" version | head -1)"
echo "cores       :"
"$CLI" core list | sed 's/^/  /'
echo "libraries   :"
"$CLI" lib list | sed 's/^/  /'
echo
echo "ต่อไป: ./scripts/build_all.sh   (คอมไพล์ทั้ง 4 สเก็ตช์)"
echo "หมายเหตุ: เพิ่ม $CLI_DIR ใน PATH ของ shell ด้วย (เช่นใน ~/.bashrc)"
