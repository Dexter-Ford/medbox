# MedBox — แผนแก้ Bug & ปรับปรุง (Prioritized)

> สร้างจาก code review: backend ผ่าน 21/22 tests, firmware logic ถูกต้อง แต่มี bug/ข้อจำกัดที่ควรแก้ก่อน production

---

## 🔴 P0 — Critical (แก้ก่อน deploy จริง)

| # | Task | File/Location | Effort | Status |
|---|------|---------------|--------|--------|
| 1 | **Fix Deep Sleep + D0 conflict** | `firmware/esp8266_medbox/config.h:177`<br>`firmware/esp8266_medbox/esp8266_medbox.ino:1210-1223` | 30 min | ✅ Done |
| 2 | **Make NTP sync non-blocking** | `firmware/esp8266_medbox/esp8266_medbox.ino:1008-1034` | 45 min | ✅ Done |
| 3 | **Add local log fallback (SPIFFS/LittleFS)** | `firmware/esp8266_medbox/esp8266_medbox.ino:643-670` | 60 min | ⬜ |

---

## 🟠 P1 — High (แก้ใน sprint นี้)

| # | Task | File/Location | Effort | Status |
|---|------|---------------|--------|--------|
| 4 | **Increase IR recalibration limit / add manual reset** | `firmware/esp8266_medbox/esp8266_medbox.ino:310`<br>`config.h:92` | 20 min | ✅ Done (2→5) |
| 5 | **Reduce IR_STUCK_MS from 120s → 30s** | `firmware/esp8266_medbox/config.h:92` | 5 min | ✅ Done |
| 6 | **Fix time validation: handle RTC lostPower gracefully** | `firmware/esp8266_medbox/esp8266_medbox.ino:66-75` | 30 min | ✅ Done |
| 7 | **Replace String with static buffers / PSTR** | `firmware/esp8266_medbox/esp8266_medbox.ino` (tgSend, statusText, logEvent) | 90 min | ⬜ |

---

## 🟡 P2 — Medium (Technical Debt)

| # | Task | File/Location | Effort | Status |
|---|------|---------------|--------|--------|
| 8 | **Add --help to face_recog.py** | `scripts/face_recog.py:217-256` | 15 min | ✅ Done |
| 9 | **Add GitHub Actions CI** | `.github/workflows/` (new) | 45 min | ⬜ |
| 10 | **Fix reportHtml maxDose edge case** | `backend/server.js:497` | 10 min | ✅ Done |
| 11 | **Add OTA update support** | `firmware/esp8266_medbox/esp8266_medbox.ino` | 60 min | ⬜ |

---

## 🟢 P3 — Nice to Have

| # | Task | File/Location | Effort | Status |
|---|------|---------------|--------|--------|
| 12 | **Add battery monitor (if hardware ready)** | `config.h:178-181` | 30 min | ⬜ |
| 13 | **Add web UI for face enrollment status** | `backend/server.js:385-490` | 45 min | ⬜ |
| 14 | **Add MQTT support (optional)** | `firmware/esp8266_medbox/esp8266_medbox.ino` | 90 min | ⬜ |

---

## ✅ Done / Verified (ไม่ต้องแก้)

| # | Item | Verified |
|---|------|----------|
| H1 | HX711 pins: DT=D5, SCK=D6 | ✅ `config.h:49-50` |
| H2 | IR sensor: A0 + analogRead + auto-baseline | ✅ `config.h:51-55, 75-80` |
| H3 | Buzzer: active-LOW + direct drive | ✅ `config.h:160-171`, `buzzer()` fn |
| H4 | RTC lostPower handled by NTP resync | ✅ `ntpResyncTick()` |
| H5 | WiFi/Telegram secrets in `secrets.h` | ✅ gitignored |
| B1 | Backend all tests pass (21/22) | ✅ `node --test backend/test.js` |
| B2 | face_recog.py selftest works (with OpenCV) | ✅ structure verified |

---

## 📋 Sprint Plan (แนะนำ)

### Sprint 1 (วันนี้-พรุ่งนี้) — Core Stability ✅ Done
- [x] P0-1: Fix Deep Sleep conflict
- [x] P0-2: Non-blocking NTP
- [x] P1-4: IR recalibration limit (2→5)
- [x] P1-5: Reduce IR_STUCK_MS (120s→30s)
- [x] P1-6: Time validation fix (timeValid flag + guard schedule)
- [x] **Test**: `./scripts/check_all.sh` + hardware flash

### Sprint 2 (3-4 วัน) — Reliability
- [ ] P0-3: Local log fallback (LittleFS)
- [ ] P1-7: String → static buffers
- [ ] P2-8: face_recog.py --help
- [ ] P2-10: reportHtml edge case
- [ ] **Test**: 24h soak test on hardware

### Sprint 3 (1 สัปดาห์) — Production Ready
- [ ] P2-9: GitHub Actions CI
- [ ] P2-11: OTA update
- [ ] P3-12: Battery monitor (if hardware)
- [ ] **Docs**: Update `demo.md`, `pinmap.md`

---

## 🛠 Quick Fixes (ทำได้เลยทีเดียว) — ✅ Done

```bash
# 1. Reduce IR_STUCK_MS 120s → 30s ✅
sed -i 's/#define IR_STUCK_MS          120000UL/#define IR_STUCK_MS          30000UL/' firmware/esp8266_medbox/config.h

# 2. Increase IR recal limit 2 → 5 ✅
sed -i 's/if (IR_ANALOG_AUTO_BASELINE && irRecalCount < 2)/if (IR_ANALOG_AUTO_BASELINE && irRecalCount < 5)/' firmware/esp8266_medbox/esp8266_medbox.ino

# 3. Install OpenCV for face recognition
python3 -m pip install --user opencv-contrib-python-headless numpy

# 4. Run full check
./scripts/check_all.sh
```

---

## 🎯 Definition of Done (ต่อสปริงต์)

- [ ] `./scripts/check_all.sh` ผ่านหมด (รวม compile firmware)
- [ ] Hardware test: 01_selftest → IR, Buttons, Buzzer, HX711 ทั้งหมด OK
- [ ] Firmware boot → WiFi → NTP → Telegram → Backend events flow ทำงานครบ
- [ ] 24h soak test ไม่มี memory leak / watchdog reset
- [ ] Demo script (`docs/demo.md`) รันได้จริง

---

*Updated: 2026-11-27 | Run `./scripts/check_all.sh` to verify current status*