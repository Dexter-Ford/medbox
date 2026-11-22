#pragma once
/*
 * config.h — ESP32-CAM node (medbox-cam)
 * -------------------------------------------------
 * ค่าที่เป็นความลับ (WiFi password, IP backend) ให้ใส่ใน secrets.h
 * ซึ่งถูก .gitignore ไว้ (ดู secrets.h.example)
 */

#if __has_include("secrets.h")
#include "secrets.h"
#endif

#define DEVICE_NAME "medbox-cam"

// ---------------- WiFi ----------------
#ifndef WIFI_SSID
#define WIFI_SSID "YOUR_WIFI_SSID"        // ใส่ใน secrets.h (ค่าเดียวกับกล่องยา)
#endif
#ifndef WIFI_PASSWORD
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD" // ใส่ใน secrets.h
#endif

// ---------------- backend ตรวจใบหน้า ----------------
// ว่าง = ตอบ match=false พร้อมบอกเหตุผล (ไม่แกล้งผ่าน)
#ifndef FACE_API_URL
#define FACE_API_URL ""   // เช่น "http://192.168.1.10:3000/api/face/verify"
#endif

// เปิดไฟ flash LED ช่วยตอนถ่ายภาพยืนยันใบหน้า
#ifndef USE_FLASH_LED
#define USE_FLASH_LED 1
#endif
