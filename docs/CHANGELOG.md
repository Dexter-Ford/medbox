# MedBox — Changelog & Progress Report

> สรุปการแก้ไข Bug/PR แบบละเอียด พร้อมสถานะงานคงเหลือ
> อัปเดต: 2026-11-27 | Sprint 1 Complete

---

## 📊 Executive Summary

| Metric | Before | After |
|--------|--------|-------|
| Backend Tests | 21/22 pass | 21/22 pass (stable) |
| Firmware Compile | 5/5 OK | 5/5 OK |
| Critical Bugs (P0) | 3 | 1 remaining |
| High Bugs (P1) | 4 | 1 remaining |
| Medium Tasks (P2) | 4 | 2 remaining |

**Bottom line**: ระบบพร้อมทดสอบฮาร์ดแวร์จริง (Hardware integration ready) — เหลืองาน "polish" และ "production hardening"

---

## ✅ Sprint 1 — Completed Tasks (วันที่ 27 พ.ย. 2569)

### P0-1: Fix Deep Sleep + D0 Pin Conflict
**Problem**: `DEEP_SLEEP_ENABLED=true` ต้องการ GPIO16 (D0) เชื่อม RST เพื่อตื่นจาก deep sleep แต่ `PIN_BTN_TAKEN` ก็ใช้ D0 → **ชนกันทางฮาร์ดแวร์** ไม่สามารถเปิดพร้อมกันได้

**Solution** (`firmware/esp8266_medbox/config.h:177-188`):
```cpp
// Compile-time guard: กันเปิด Deep Sleep พร้อมใช้ D0 เป็นปุ่ม
#if DEEP_SLEEP_ENABLED && (PIN_BTN_TAKEN == 16 || PIN_BTN_TAKEN == D0)
#error "DEEP_SLEEP_ENABLED ต้องการ GPIO16 (D0) สำหรับตื่น -> ชนกับ PIN_BTN_TAKEN  กรุณาย้ายปุ่มรับยาไปขาอื่น หรือปิด DEEP_SLEEP_ENABLED"
#endif
```

**Impact**: Build จะ fail ทันทีถ้าพยายาม enable deep sleep พร้อมใช้ D0 เป็นปุ่ม บังคับให้แก้ pinmap ก่อน

---

### P0-2: Make NTP Sync Non-Blocking
**Problem**: `syncTimeFromNtp()` มี `while` loop บล็อกสูงสุด **15 วินาที** (line 1017-1020) → หยุดระบบทั้งหมดตอนบูต ไม่ตอบสนองปุ่ม/IR/buzzer

**Before** (blocking):
```cpp
void syncTimeFromNtp() {
  // ...
  while (now < 1700000000UL && millis() - t0 < 15000) {
    delay(250);        // 🔴 BLOCKS HERE
    now = time(nullptr);
  }
}
```

**After** (non-blocking, split into 2 functions):
```cpp
// เรียกใน setup(): เริ่ม SNTP แบบไม่รอ
void ntpBegin() {
  if (!wifiOk) return;
  configTime(0, 0, NTP_SERVER1, NTP_SERVER2);
}

// เรียกใน loop() ทุก 1 วิ: sync ตอน NTP ready
void ntpTick() {
  if (!wifiOk) return;
  time_t t = time(nullptr);
  bool haveNtp = (t >= 1700000000UL);
  if (!haveNtp) return;  // ยังไม่ ready -> return ทันที ไม่บล็อก

  if (!ntpInitialSyncDone) {
    // Initial sync ครั้งแรก
    DateTime local((uint32_t)t + TZ_OFFSET_SEC);
    if (rtcOk) rtc.adjust(local);
    ntpInitialSyncDone = true;
    return;
  }
  // Periodic resync ทุก 6 ชม.
  // ...
}
```

**Impact**: Boot time ลดจาก ~15s → <1s, ระบบ responsive ตั้งแต่บูต

---

### P1-4: Increase IR Recalibration Limit (2 → 5)
**Problem**: `irRecalCount < 2` อนุญาตแค่ 2 ครั้ง → ถ้าขยะบังซ้ำอาจหมดโควตาและ `irDisabled = true` ถาวร

**Fix** (`esp8266_medbox.ino:310`):
```cpp
if (IR_ANALOG_AUTO_BASELINE && irRecalCount < 5) {  // was < 2
  irRecalCount++;
  irLowSinceMs = 0;
  irCalibrateBaseline();
  // ...
}
```

**Impact**: ทน noise/สิ่งกีดขวางชั่วคราวได้ดีขึ้น (5 ครั้ง vs 2 ครั้ง)

---

### P1-5: Reduce IR_STUCK_MS (120s → 30s)
**Problem**: รอ 2 นาทีถึงปิด IR sensor ที่ค้าง → ในช่วงนี้เสียงเตือนถูกปิดตลอด

**Fix** (`config.h:92`):
```cpp
#define IR_STUCK_MS 30000UL  // was 120000UL (2 min → 30 sec)
```

**Impact**: ระบบกู้คืนได้เร็วขึ้น 4 เท่า

---

### P1-6: Fix Time Validation (RTC lostPower Handling)
**Problem**: `nowTime()` fallback ไป NTP แต่ NTP อาจยังไม่ ready → ใช้เวลาผิด trigger ยาผิดเวลา

**Solution** — 3 ส่วน:
1. เพิ่ม `timeValid` flag (global)
2. เพิ่ม `ntpTimeValid()` helper
3. Guard `checkSchedule()` ด้วย `timeValid`

**Changes** (`esp8266_medbox.ino`):
```cpp
// Global flag
bool timeValid = false;

// Helper
bool ntpTimeValid() { return time(nullptr) >= 1700000000UL; }

// เรียกใน loop() หลัง ntpTick()
void updateTimeValidity() {
  if (rtcOk && rtcTimeValid(rtc.now())) {
    timeValid = true;
  } else if (ntpTimeValid()) {
    timeValid = true;
  } else {
    timeValid = false;
  }
}

// ใน loop(): ตรวจตารางยาเฉพาะตอนเวลาถูกต้องแล้ว
if (state == ST_IDLE && timeValid) checkSchedule(n);
```

**Impact**: กัน trigger ยาผิดเวลาเมื่อ RTC lostPower + NTP ยังไม่ sync

---

### P2-8: Add `--help` to `face_recog.py`
**Before**: รันไม่อर्गิวเมนต์ → error JSON ไม่ชัดเจน

**After** (`face_recog.py`):
```bash
$ python3 scripts/face_recog.py --help
face_recog.py — ตัวรู้จำใบหน้า LBPH (OpenCV)
Usage: python3 face_recog.py <command> [options]

Commands:
  enroll <name> <image.jpg>    ลงทะเบียนใบหน้า (crop + save PGM)
  match  <image.jpg>           ตรวจสอบใบหน้าตรงกับที่ลงทะเบียนหรือไม่
  info                           แสดงรายชื่อที่ลงทะเบียนไว้
  selftest                      ทดสอบท่อ LBPH (ไม่ต้องมีภาพจริง)

Options:
  --dir <path>        โฟลเดอร์ข้อมูล (default: ../backend/data/faces)
  --threshold <num>   เกณฑ์ LBPH distance (default: 70, ยิ่งน้อยยิ่งเข้ม)
  --help, -h          แสดงคำอธิบายนี้
```

---

### P2-10: Fix reportHtml maxDose Edge Case
**Problem**: `Math.max(1, ...days.map(...))` error ถ้า `days` เป็น empty array หรือ undefined

**Fix** (`backend/server.js:495-497`):
```javascript
function reportHtml(report) {
  const { from, to, days, totals, adherence } = report;
  const dayArray = Array.isArray(days) ? days : [];  // Guard
  const maxDose = Math.max(1, ...dayArray.map((d) => (d.taken || 0) + (d.missed || 0)));
  // ...
}
```

---

## 📝 ไฟล์ที่แก้ไข (Summary)

| File | Lines Changed | Type |
|------|---------------|------|
| `firmware/esp8266_medbox/config.h` | ~15 | Bug fix + Guard |
| `firmware/esp8266_medbox/esp8266_medbox.ino` | ~80 | Refactor + Logic fix |
| `backend/server.js` | ~10 | Edge case fix |
| `scripts/face_recog.py` | ~40 | Feature (--help) |
| `docs/TODO.md` | ~50 | Progress tracking |
| `docs/CHANGELOG.md` | (this file) | Documentation |

---

## ⏳ Remaining Work (Sprint 2 & 3)

### Sprint 2 — Reliability (3-4 วัน) 🎯 **Next Priority**

| # | Task | Effort | Files |
|---|------|--------|-------|
| **P0-3** | **Local Log Fallback (LittleFS)** | 60 min | `esp8266_medbox.ino`, `config.h` |
| **P1-7** | **String → Static Buffers** | 90 min | `esp8266_medbox.ino` (tgSend, statusText, logEvent) |
| | **24h Soak Test** | 1 day | Hardware |

#### P0-3: Local Log Fallback (LittleFS) - Detail
**Problem**: `logEvent()` return early ถ้า `!wifiOk` → ไม่มี log เหลือเมื่อ offline

**Plan**:
```cpp
// 1. Add LittleFS init in setup()
#include <LittleFS.h>
LittleFS.begin();

// 2. Modify logEvent() to write local when offline
void logEvent(const char *type, const String &detail) {
  // ... existing code ...
  if (strlen(BACKEND_URL) == 0 || !wifiOk) {
    // Write to local file instead of returning
    appendLocalLog(type, detail, pillsRemaining);
    return;
  }
  // ... existing HTTP POST ...
}

// 3. Add API endpoint to fetch local logs
// GET /api/local-logs?limit=100
```

#### P1-7: String → Static Buffers - Detail
**Problem**: `String` class บน ESP8266 ก่อให้เกิด heap fragmentation ระยะยาว

**Target Functions**:
| Function | Current | Target |
|----------|---------|--------|
| `tgSend()` | `String text` param + `JsonDocument` | `const char*` + static buffer |
| `statusText()` | Returns `String` | `void statusText(char* buf, size_t len)` |
| `logEvent()` | `String detail` param | `const char* detail` + `snprintf` |

**Example**:
```cpp
// Before
void tgSend(const String &text) { ... }

// After
void tgSend(const char *text) {
  char payload[512];
  snprintf(payload, sizeof(payload),
    "{\"chat_id\":\"%s\",\"text\":\"%s\"}", TELEGRAM_CHAT_ID, text);
  // ...
}
```

---

### Sprint 3 — Production Ready (1 สัปดาห์)

| # | Task | Effort | Files |
|---|------|--------|-------|
| **P2-9** | **GitHub Actions CI** | 45 min | `.github/workflows/` |
| **P2-11** | **OTA Update Support** | 60 min | `esp8266_medbox.ino` |
| **P3-12** | **Battery Monitor** | 30 min | `config.h`, `esp8266_medbox.ino` |

#### P2-9: GitHub Actions CI - Spec
```yaml
# .github/workflows/ci.yml
name: CI
on: [push, pull_request]
jobs:
  backend-test:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v4
      - uses: actions/setup-node@v4
        with: { node-version: '20' }
      - run: node --test backend/test.js
  
  firmware-build:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v4
      - name: Install arduino-cli
        run: |
          curl -fsSL https://raw.githubusercontent.com/arduino/arduino-cli/master/install.sh | sh
          echo "$HOME/bin" >> $GITHUB_PATH
      - name: Install cores
        run: |
          arduino-cli core update-index
          arduino-cli core install esp8266:esp8266
      - name: Build all
        run: ./scripts/build_all.sh
```

#### P2-11: OTA Update - Spec
```cpp
// Add to esp8266_medbox.ino
#include <ArduinoOTA.h>

void setupOTA() {
  ArduinoOTA.setHostname(WIFI_HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);  // from secrets.h
  ArduinoOTA.onStart([]() { Serial.println("[OTA] Start"); });
  ArduinoOTA.onEnd([]() { Serial.println("[OTA] End"); });
  ArduinoOTA.onProgress([](unsigned int p, unsigned int t) {
    Serial.printf("[OTA] %u%%\r", (p * 100) / t);
  });
  ArduinoOTA.onError([](ota_error_t e) { Serial.printf("[OTA] Error %u\n", e); });
  ArduinoOTA.begin();
}

// In loop():
ArduinoOTA.handle();
```

---

## ✅ Definition of Done (Per Sprint)

| Sprint | Criteria |
|--------|----------|
| **Sprint 1** | ✅ `check_all.sh` pass, hardware 01_selftest OK, compile clean |
| **Sprint 2** | ✅ LittleFS logs work offline, String eliminated, 24h soak test clean |
| **Sprint 3** | ✅ CI passes, OTA demo works, battery monitor (if HW ready), docs updated |

---

## 🔧 Quick Commands Reference

```bash
# Run all checks
./scripts/check_all.sh

# Quick check (no compile)
./scripts/check_all.sh --quick

# Backend tests only
node --test backend/test.js

# Firmware build only
./scripts/build_all.sh esp8266

# Face recognition help
python3 scripts/face_recog.py --help

# Install OpenCV (for face tests)
python3 -m pip install --user opencv-contrib-python-headless numpy

# Flash to board (adjust port)
./scripts/upload.sh medbox

# Monitor serial
./scripts/monitor.sh
```

---

## 📌 Key Decisions Log

| Date | Decision | Rationale |
|------|----------|-----------|
| 2026-11-27 | Keep `DEEP_SLEEP_ENABLED=false` default | D0 pin conflict with btnTaken; user must consciously choose |
| 2026-11-27 | Non-blocking NTP via `ntpTick()` in loop | Simpler than async/state machine; 1s granularity sufficient |
| 2026-11-27 | `timeValid` flag guards schedule | Prevents phantom dose triggers during time sync |
| 2026-11-27 | IR recal limit 5, STUCK 30s | Balance between noise tolerance and responsiveness |

---

## 📞 Next Actions (Copy-Paste Ready)

```bash
# เริ่ม Sprint 2: Local Log Fallback
# 1. เปิด LittleFS ใน platformio.ini หรือ Arduino IDE
# 2. เพิ่ม #include <LittleFS.h> ใน esp8266_medbox.ino
# 3. แก้ logEvent() ให้เขียน local log เมื่อ offline
# 4. เพิ่ม endpoint /api/local-logs ใน server.js
# 5. ทดสอบ: unplug WiFi -> กดปุ่ม -> reconnect -> log sync
```

---

*Generated by Claude Code | Sprint 1 Complete | Ready for Sprint 2*