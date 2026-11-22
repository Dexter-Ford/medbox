/*
 * esp32cam_node.ino — โหนดกล้อง/สแกนหน้า (ESP32-CAM AI-Thinker)
 * ---------------------------------------------------------------
 * แยกบอร์ดจาก ESP8266 เพราะ ESP8266 ไม่มี RAM พอทำ image processing
 *
 * สิ่งที่ทำ:
 *   GET /ping    -> {"ok":true}                     (ให้ ESP8266 เช็คว่าออนไลน์)
 *   GET /verify  -> ถ่ายภาพ -> ส่งให้ backend ตรวจใบหน้า -> {"match":true/false}
 *   GET /capture -> ภาพ JPEG 1 เฟรม (ไว้ debug/ดูในเบราว์เซอร์)
 *
 * การติดตั้ง library:
 *   arduino-cli lib install "esp32-camera"
 *   (core esp32 3.x ไม่มี esp_camera.h ในตัวแล้ว)
 *
 * วิธีแฟลช (ESP32-CAM ไม่มีพอร์ต USB):
 *   1. ต่อ GPIO0 -> GND, จ่าย 5V (>=1A) + C 100–470µF คร่อม 5V/GND
 *   2. FTDI: TX->U0R(3), RX->U0T(1), GND->GND (ห้ามต่อ VCC จาก FTDI ถ้าจ่าย 5V แยก)
 *   3. Upload -> ถอด jumper GPIO0 ออกจาก GND -> กด RST
 *   FQBN: esp32:esp32:esp32cam  (Board: AI Thinker ESP32-CAM)
 *
 * ตั้งค่า WiFi / FACE_API_URL ที่ config.h (+ secrets.h สำหรับค่าลับ)
 */
#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include "esp_camera.h"
#include "config.h"

// ---------------- ขากล้อง AI-Thinker ----------------
#define PWDN_GPIO_NUM     32
#define RESET_GPIO_NUM    -1
#define XCLK_GPIO_NUM      0
#define SIOD_GPIO_NUM     26
#define SIOC_GPIO_NUM     27
#define Y9_GPIO_NUM       35
#define Y8_GPIO_NUM       34
#define Y7_GPIO_NUM       39
#define Y6_GPIO_NUM       36
#define Y5_GPIO_NUM       21
#define Y4_GPIO_NUM       19
#define Y3_GPIO_NUM       18
#define Y2_GPIO_NUM        5
#define VSYNC_GPIO_NUM    25
#define HREF_GPIO_NUM     23
#define PCLK_GPIO_NUM     22

#define FLASH_LED_PIN      4

WebServer server(80);
bool camOk = false;

bool initCamera() {
  camera_config_t config;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer   = LEDC_TIMER_0;
  config.pin_d0 = Y2_GPIO_NUM;
  config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM;
  config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM;
  config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM;
  config.pin_d7 = Y9_GPIO_NUM;
  config.pin_xclk = XCLK_GPIO_NUM;
  config.pin_pclk = PCLK_GPIO_NUM;
  config.pin_vsync = VSYNC_GPIO_NUM;
  config.pin_href = HREF_GPIO_NUM;
  config.pin_sccb_sda = SIOD_GPIO_NUM;
  config.pin_sccb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn = PWDN_GPIO_NUM;
  config.pin_reset = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;
  config.frame_size = FRAMESIZE_QVGA;   // 320x240 พอสำหรับสแกนหน้า
  config.jpeg_quality = 12;
  config.fb_count = 1;

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("[CAM] init failed 0x%x\n", err);
    return false;
  }
  return true;
}

void sendJson(int code, const String &body) {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(code, "application/json", body);
}

void handlePing() {
  JsonDocument doc;
  doc["ok"] = true;
  doc["device"] = DEVICE_NAME;
  doc["cam"] = camOk;
  String out;
  serializeJson(doc, out);
  sendJson(200, out);
}

void handleCapture() {
  if (!camOk) { sendJson(503, "{\"error\":\"camera not ready\"}"); return; }
  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) { sendJson(503, "{\"error\":\"capture failed\"}"); return; }
  server.sendHeader("Content-Disposition", "inline; filename=capture.jpg");
  server.send_P(200, "image/jpeg", (const char *)fb->buf, fb->len);
  esp_camera_fb_return(fb);
}

// ถ่ายภาพแล้วส่งไป backend เพื่อตรวจใบหน้า
void handleVerify() {
  if (!camOk) { sendJson(503, "{\"match\":false,\"reason\":\"camera not ready\"}"); return; }

#if USE_FLASH_LED
  digitalWrite(FLASH_LED_PIN, HIGH);
  delay(120);                     // ให้กล้องปรับแสงก่อนถ่าย
#endif
  camera_fb_t *fb = esp_camera_fb_get();
#if USE_FLASH_LED
  digitalWrite(FLASH_LED_PIN, LOW);
#endif
  if (!fb) { sendJson(503, "{\"match\":false,\"reason\":\"capture failed\"}"); return; }

  if (strlen(FACE_API_URL) == 0) {
    esp_camera_fb_return(fb);
    sendJson(501, "{\"match\":false,\"reason\":\"FACE_API_URL not configured\"}");
    return;
  }

  WiFiClient client;
  HTTPClient http;
  http.setTimeout(8000);
  if (!http.begin(client, FACE_API_URL)) {
    esp_camera_fb_return(fb);
    sendJson(502, "{\"match\":false,\"reason\":\"backend unreachable\"}");
    return;
  }
  http.addHeader("Content-Type", "image/jpeg");
  http.addHeader("X-Device", DEVICE_NAME);
  int code = http.POST(fb->buf, fb->len);
  esp_camera_fb_return(fb);

  if (code <= 0) {
    sendJson(502, "{\"match\":false,\"reason\":\"backend error\"}");
    return;
  }
  String body = http.getString();
  http.end();
  Serial.printf("[VERIFY] backend %d -> %s\n", code, body.c_str());

  // ส่งต่อคำตอบของ backend ให้ ESP8266 (ต้องมีฟิลด์ match)
  if (body.indexOf("\"match\"") < 0) body = "{\"match\":false}";
  sendJson(200, body);
}

void setup() {
  Serial.begin(115200);
  delay(300);
  pinMode(FLASH_LED_PIN, OUTPUT);
  digitalWrite(FLASH_LED_PIN, LOW);

  camOk = initCamera();
  Serial.printf("[CAM] %s\n", camOk ? "ready" : "FAILED");

  WiFi.mode(WIFI_STA);
  WiFi.setHostname(DEVICE_NAME);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(300);
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("[WiFi] IP=%s\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("[WiFi] ต่อไม่ติด");
    if (strcmp(WIFI_SSID, "YOUR_WIFI_SSID") == 0) {
      Serial.println("[WiFi] !! ยังไม่ได้ตั้งค่า SSID/PASSWORD — แก้ใน secrets.h");
    }
  }

  server.on("/ping", handlePing);
  server.on("/verify", handleVerify);
  server.on("/capture", handleCapture);
  server.begin();
  Serial.println("[HTTP] server started :80");
}

void loop() {
  server.handleClient();
}
