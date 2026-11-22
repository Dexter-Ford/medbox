# โครงงานกล่องยาแจ้งเตือน (MedBox)

กล่องยาแจ้งเตือนผู้สูงอายุ: ESP8266 เป็นตัวหลัก + ESP32-CAM เป็นด่านสแกนหน้า
และเว็บแอปสำหรับดูประวัติ/แจ้งเตือน

## โครงสร้าง

```
โครงงาน/
├── README.md
├── .gitignore            กัน secrets.h / build/ / backend/data/ ออกจาก git
├── docs/
│   ├── pinmap.md        ตารางขา + เหตุผลการเลือกขา
│   ├── bom.md           รายการอุปกรณ์ / สิ่งที่ยังขาด
│   └── demo.md          ★ สคริปต์สาธิต 10 นาที + แผนสำรอง + Q&A
├── firmware/
│   ├── 01_selftest/        ★ ใช้ก่อนอย่างอื่น: ทดสอบฮาร์ดแวร์ + หาขา I2C จริง
│   ├── 02_calibrate_hx711/ ★ คาลิเบรต load cell (หา LOADCELL_CALIBRATION / PILL_WEIGHT_G)
│   ├── 03_ir_test/         ★ ทดสอบ/ปรับ IR D7 (หมุน trimpot + สรุปผ่าน/ไม่ผ่าน)
│   ├── 04_buzzer_test/     ★ หา "ขั้ว" บัซเซอร์ D8 + สั่งเงียบได้ทันที (บูตมาเงียบ)
│   ├── esp8266_medbox/     เฟิร์มแวร์หลัก (flowchart ทั้งหมด) + config.h/secrets.h
│   └── esp32cam_node/      โหนดกล้อง (แยกบอร์ด) + config.h/secrets.h
├── scripts/
│   ├── install_toolchain.sh  ติดตั้ง arduino-cli + core + ไลบรารี + Node (ไม่ต้อง sudo)
│   ├── build_all.sh          คอมไพล์ทั้ง 6 สเก็ตช์
│   ├── check_all.sh          ★ ตรวจทั้งโปรเจกต์ในคำสั่งเดียว (คอมไพล์ + เทสต์ + ตัวรู้จำใบหน้า)
│   ├── upload.sh             คอมไพล์ + อัปโหลดขึ้นบอร์ด
│   ├── monitor.sh            เปิด Serial Monitor (สลับไป host ให้เองถ้าอยู่ใน Flatpak)
│   ├── serial_reset_cap.py   รีเซ็ตบอร์ด + ดัก serial ลงไฟล์ (stdlib ล้วน ไม่ต้องใช้ pyserial)
│   └── face_recog.py         ★ รู้จำใบหน้า (OpenCV LBPH): enroll / match / info / selftest
└── backend/
    ├── server.js           API เก็บ log + สถิติ + /enroll + /report + /schedule (เว็บครบชุด)
    └── test.js             เทสต์ API (node --test backend/test.js)
```

## บอร์ดที่ตรวจพบ (อัตโนมัติ)

```
Chip : ESP8266EX   MAC 8c:aa:b5:68:89:76
Flash: 4MB         Crystal 26MHz
Port : /dev/ttyUSB0 (FTDI FT232R, ต้องตั้ง jumper เป็น 3.3V)
FQBN : esp8266:esp8266:nodemcuv2
```

## ผลทดสอบฮาร์ดแวร์จริง (แฟลช 01_selftest แล้วอ่าน Serial)

```
MedBox hardware self-test
Chip : 00688976  Flash: 4096 KB  Free heap: ~50 KB
[1/6] D1=SDA / D2=SCL -> พบ 4 อุปกรณ์
      0x3C = OLED SSD1306
      0x57 = EEPROM AT24C32 (บนบอร์ด DS3231)
      0x5F = อุปกรณ์ไม่ทราบรุ่น
      0x68 = RTC DS3231
      D2/D1 (สลับ), D6/D5, D5/D6, D3/D4, D4/D3 -> 0 อุปกรณ์
[2/6] RTC  : OK  แต่ lostPower (ถ่าน CR2032 หมด -> ต้อง sync เวลาใหม่)
      OLED : OK  ที่ 0x3C
[3/6] HX711: ไม่ตอบทุกคู่ขาที่ลอง (DT=D6/SCK=D5, D5/D6, D6/D4, D4/D6)
[4/6] ปุ่ม  : ไม่มีการกดระหว่างทดสอบ 10 วินาที (ยังไม่ต่อปุ่ม/ยังไม่กด)
[5/6] WiFi : OK  (เห็นเครือข่าย tintin_2.4GHz -58 dBm ฯลฯ)
[6/6] A0   : ~0.01 V = ลอย (ยังไม่ต่อ divider วัดแบต)
```

**สรุปสิ่งที่ต้องแก้ที่ตัวฮาร์ดแวร์ (รอบที่ 1)**
1. I2C ต่อที่ **D1=SDA, D2=SCL** — กลับกับค่าตั้งต้นของ Arduino แล้ว (แก้ใน `config.h` ให้แล้ว)
2. HX711 ยังไม่ตอบ → ตรวจ VCC/GND และ DT->D6, SCK->D5 (หรือยังไม่ได้ต่อเข้า)
3. ถ่าน CR2032 ของ DS3231 หมด → เปลี่ยนถ่าน แล้ว sync เวลาผ่าน NTP/Telegram
4. ปุ่ม 2 ตัว / buzzer ยังไม่มีการตอบสนอง → ยังไม่ได้ต่อ หรือต่อขาไม่ตรงตาม pinmap

## รอบที่ 2 — สิ่งที่เปลี่ยนหลังผู้ใช้ต่อฮาร์ดแวร์เพิ่ม

| เรื่อง | สถานะ |
|---|---|
| HX711 | **ใช้งานได้แล้ว** — ต้องต่อ **DT→D5, SCK→D6** (สลับจากค่าที่เคยเข้าใจ) แก้ใน `config.h` ให้แล้ว |
| IR sensor | ขา **D7/GPIO13** — ต่อแล้ว: **VCC→3V3, GND→G, OUT→D7** แต่ยัง **OUT ค้าง LOW** → ต้องแก้ไฟเลี้ยง/trimpot (ดูหัวข้อ "ทดสอบ/ปรับ IR ให้ผ่าน" ด้านล่าง) |
| Buzzer | **ต่อที่ D8/GPIO15 แล้ว** — โมดูล passive 5V (3 ขา): `VCC→VIN(5V)`, `GND→G`, `I-O→D8`; D8 มี pull-down บนบอร์ดจึงเงียบตอนบูต |
| RTC | ถ่าน CR2032 **ยังหมด/ไม่ติด** (อ่านได้ 2000-01-01) → NTP จะเขียนเวลาลง RTC อัตโนมัติ (ซิงค์ซ้ำทุก 6 ชม.) |
| WiFi/Telegram | ใส่ SSID/รหัส และ Bot token/chat id ใน `config.h` แล้ว |

### ผลทดสอบฮาร์ดแวร์จริง รอบที่ 2 (แฟลช `01_selftest` ผ่าน FTDI `3V3` สำเร็จ)

```
[1/7] I2C bus: SDA=GPIO5 / SCL=GPIO4 -> พบ 4 อุปกรณ์
      0x3C = OLED SSD1306
      0x57 = EEPROM AT24C32 (บนบอร์ด DS3231)
      0x5F = อุปกรณ์ไม่ทราบรุ่น (ไม่กระทบระบบ)
      0x68 = RTC DS3231
[2/7] RTC  : OK  แต่ 2000-01-01 00:34  -> ยืนยันว่าถ่านสำรองหมด (NTP จะแก้ให้)
      OLED : OK
[3/7] HX711: DT=D6/SCK=D5 ไม่ตอบ  ->  DT=D5 / SCK=D6 = พร้อม
      raw = -15147 .. 1513 (ต่างกัน 16660)  -> คาลิเบรตต่อได้
[4/7] IR   : D7 ไม่ได้ต่อ (ถอดสายออก) -> ขาลอยอ่าน LOW ไม่ใช่ความผิดของเซนเซอร์
[5/7] ปุ่ม  : ไม่มีการกดระหว่างทดสอบ (ต้องมีคนกดตอนรันจริง)
[6/7] WiFi : OK 5 เครือข่าย  (tintin_2.4GHz -63 dBm)
[7/7] A0   : 0.01 V = ลอย (ยังไม่ต่อ divider)
สรุป: I2C OK | OLED OK | RTC OK | HX711 OK | IR - (ยังไม่ต่อ)
```

**สิ่งที่แก้โค้ดไปหลังผลรอบนี้**
1. `PIN_HX711_DT = D5`, `PIN_HX711_SCK = D6` (ทั้ง `config.h`, `01_selftest`, `02_calibrate_hx711`)
2. ขา IR เปลี่ยนเป็น `INPUT_PULLUP` — สำคัญมาก: ถ้า**ยังไม่ต่อโมดูล IR** ขา D7 จะลอยและอ่าน LOW
   ซึ่งโค้ดเดิมจะเข้าใจผิดว่า "มีคนอยู่ตลอด" แล้วปิดเสียงเตือนทุกครั้ง (ตอนนี้จะอ่าน HIGH = ไม่มีคน)
3. อัปเดตข้อความใน self-test ให้แยกได้ว่า "เซนเซอร์เสีย" กับ "ยังไม่ได้ต่อ"

> **ยังค้างอยู่:** ต้องรัน self-test อีกรอบ **โดยมีคนกดปุ่มทั้ง 2 ตัวและเอามือบัง IR**
> เพื่อยืนยัน `[4/7] IR` และ `[5/7] ปุ่ม` (ผลรอบนี้ไม่มีใครกด จึงขึ้น "ไม่พบ" ทั้งคู่)

### ผลรัน `esp8266_medbox` (firmware จริง) บนบอร์ด — ผ่าน

```
===== MedBox boot =====
[IR] เริ่มทำงาน ขา 13 (idle=0, active LOW)
[IR] !! อ่านค่า "มีคน" ตั้งแต่เปิดเครื่อง - ถ้าไม่ควรมีคน ให้ตรวจสาย OUT/GND/trimpot
[IR] ถ้าค่าค้างเกิน 120 วิ ระบบจะปิดการใช้ IR อัตโนมัติ (กันเสียงเตือนถูกปิดตลอด)
[OLED] OK
[RTC] OK 2026-11-15 16:59:12
[HX711] OK แต่ยังไม่คาลิเบรต -> ใช้จำนวนยาคงที่
[WiFi] OK  IP=192.168.1.115  RSSI=-67 dBm
[TIME] NTP OK -> 2026-11-15 16:59:39 (UTC+7)
[TIME] เขียนเวลาลง RTC (DS3231) แล้ว
[TG] sendMessage -> 200          <- Telegram ทำงาน (แจ้งเตือนเข้ากลุ่มแชทแล้ว)
[EVENT] boot | อุปกรณ์เริ่มทำงาน | pills=30
[READY] heap=41672 B
... (ครบ 120 วิ ที่ IR อ่านค้าง) ...
[TG] sendMessage -> 200
[EVENT] ir_stuck | ⚠️ เซนเซอร์ IR อ่านค่า "มีคน" ค้างต่อเนื่อง — ปิดการใช้ IR ชั่วคราว ...
[IR] ค่าค้าง (LOW ต่อเนื่อง) -> ปิดฟังก์ชันปิดเสียงด้วย IR
```

ยืนยันแล้ว: WiFi + NTP + เขียน RTC + Telegram Bot ส่งข้อความได้ + ระบบกัน IR ค้างทำงานจริง
เหลือเรื่องเดียวคือ **ฮาร์ดแวร์ขา D7 ที่ยังอ่าน LOW ค้าง** (ดูวิธีไล่ด้านล่าง)

### รอบที่ 3 — ทดสอบซ้ำด้วย toolchain ที่กู้คืนใหม่ (arduino-cli 1.6.0 / core 3.1.2)

แฟลชผ่าน `flatpak-spawn --host` (ใน VS Code แบบ Flatpak เปิด `/dev/ttyUSB0` ตรง ๆ ไม่ได้) ทั้ง `01_selftest` และ `esp8266_medbox` สำเร็จ

```
[1/6] หา I2C bus
  D1=SDA / D2=SCL      -> พบ 4 อุปกรณ์   <- คู่ขาที่ถูก (ยืนยันซ้ำ)
  ..พบ 0x3C (OLED SSD1306) / 0x57 (EEPROM AT24C32) / 0x5F (ไม่รู้จัก*) / 0x68 (DS3231)
[2/7] RTC: 2026-11-22 13:02:32 [OK] | OLED 0x3C [OK]
[3/7] HX711: DT=D5 / SCK=D6 [OK]  raw -19962..933 (ต่างกัน 20895) -> คาลิเบรตต่อได้
[4/7] IR: idle=0 -> [WARN] OUT ค้าง LOW ตลอด (ยังไม่หาย)
[5/7] ปุ่ม: ไม่พบทั้งคู่ (รอบนี้ไม่มีคนกด — ไฟฟ้าปกติ btn_taken=1, btn_snooze=1 = ปล่อยอยู่)
[6/7] WiFi: -62 dBm tintin_2.4GHz [OK]
[7/7] A0 = 4 (ลอย — ยังไม่ต่อ divider ปกติ)
สรุป: I2C OK / OLED OK / RTC OK / HX711 OK / IR -
```

`*` 0x5F เป็นอุปกรณ์จริงบนบัส (ตอบ ACK) แต่ไม่ตรงกับโมดูลที่รู้จัก — ไม่กระทบการทำงาน ถ้าสงสัยให้ถอดโมดูลทีละตัวแล้วสแกนซ้ำ

firmware จริงรอบนี้:

```
[WiFi] OK  IP=192.168.1.115  RSSI=-69 dBm
[TIME] NTP OK -> 2026-11-22 13:04:06 (UTC+7) -> เขียนลง RTC แล้ว
[TG] sendMessage -> 200
[READY] heap=41672 B
```


### รอบที่ 4 — จับ serial ตรวจสด (22 พ.ย. 2026 ~14:12)

รัน `python3 scripts/serial_reset_cap.py /dev/ttyUSB0 115200 95 /tmp/selftest_full.txt`
(บอร์ดรีเซ็ตเองแล้วรัน `01_selftest` ที่แฟลชค้างไว้) ได้ผลครบทุกข้อ:

```
[3/7] HX711: DT=D5 / SCK=D6 [OK]   raw -9532..-893 (ต่างกัน 8639) -> คาลิเบรตต่อได้
[4/7] IR  : ค่าตอนเริ่ม = 0  -> [WARN] OUT ค้าง LOW ตลอด
[5/7] Buzzer/LED/ปุ่ม: ยิง tone ที่ D8 (2 kHz) แล้วรอ 10 วิ
      ปุ่มรับยา: ไม่พบ [--] | ปุ่ม Snooze: ไม่พบ [--]   (ไม่มีคนกดใน 10 วิ)
[6/7] WiFi: 3 เครือข่าย (tintin_2.4GHz -62 dBm) [OK]
[7/7] A0 = 4 (0.01 V) ลอย — ปกติถ้าไม่ใช้ฟังก์ชันแบต
สรุป: I2C OK / OLED OK / RTC OK / HX711 OK / IR -
[alive] heap=47840 B  btn_taken=1  btn_snooze=1  IR=0  A0=5
```

อ่านผลรอบนี้:
- **Buzzer D8** — firmware สั่ง `tone(D8, 2000)` ทุกครั้งในข้อ [5/7] และ `tone(D8, BUZZER_FREQ_HZ)` ในโหมดเตือนจริง
  ซอฟต์แวร์ยืนยันได้แค่ว่า "สั่งงานแล้ว" ว่าเสียงออกจริงต้องฟังด้วยหู (วัดจากบอร์ดไม่ได้)
- **IR D7** — ยังค้าง LOW ตลอด 10 วิ (ไม่เคยเห็น HIGH เลย) → ต้องใช้ **5V จาก VIN + divider 1k/2k** หรือปรับ trimpot
  ทดสอบซ้ำด้วย `./scripts/upload.sh irtest` แล้วดูว่าได้ `ผล: ผ่าน [OK]`
- **ปุ่ม 2 ตัว** — ตอนปล่อยอ่าน HIGH ทั้งคู่ (`btn_taken=1 btn_snooze=1`) = สภาพ idle ถูกต้อง
  แต่ยังต้อง**มีคนกดจริงระหว่างรัน 10 วิ** เพื่อยืนยันว่าเปลี่ยนเป็น LOW

### ถ้าอัปโหลดไม่ผ่าน (Timed out waiting for packet header)

1. วัดไฟที่ขา **3V3 ของ NodeMCU** ต้องได้ ~3.3V (FTDI ต้องตั้ง jumper 3.3V และต่อ GND ร่วม)
2. ถอดสายที่ต่อกับ **D8 (GPIO15)** ออกก่อน (ถ้าอุปกรณ์ปล่อย HIGH ที่ D8 บอร์ดจะบูตไม่ขึ้น) — **เคสจริงรอบนี้คือ D7**
3. ตรวจว่าไม่ได้กดค้างที่ปุ่ม D3/GPIO0 (ค้าง LOW = โหมดแฟลชแต่บางบอร์ดค้างจนไม่ตอบ)
4. ถ้ายังไม่ผ่าน ให้กดปุ่ม RST บนบอร์ดค้างไว้แล้วปล่อยตอน CLI เริ่มเชื่อมต่อ (หรือต่อ GPIO0→GND แล้วกด RST)

### IR sensor ทำงานอย่างไร (ตามตัวอย่าง IR_Sensor_example1)

โมดูล IR แบบนี้: **ไม่มีคน = HIGH, มีคน = LOW** (มี trimpot ปรับระยะ)

```
ถึงเวลากินยา -> buzzer + LED + Telegram
     |
     +-- มีคนเดินมาหน้ากล่อง (IR = LOW)
     |      -> ปิด buzzer/LED ทันที
     |      -> ส่ง Telegram "ตรวจพบผู้ใช้อยู่หน้ากล่อง -> ปิดเสียงชั่วคราว"
     |      -> OLED ขึ้น "IR:person  MUTED"
     |      -> ยังรอผู้ใช้กดปุ่ม "รับยา" / "Snooze" (ไม่ตัดสิทธิ์)
     |
     +-- คนเดินออก (IR = HIGH นาน 5 วิ) -> กลับมาเตือนเสียง/ไฟใหม่
     |
     +-- ไม่มีใครมาเลย -> เตือนซ้ำทุก 3 นาที (เหมือนเดิม)
```

ปรับได้ใน `config.h`: `IR_ENABLED`, `IR_ACTIVE_LOW`, `IR_CONFIRM_MS`, `IR_REARM_MS`, `IR_STUCK_MS`

**ระบบกันพลาด (สำคัญ):** ถ้าขา D7 อ่าน "มีคน" ค้างต่อเนื่องเกิน `IR_STUCK_MS` (2 นาที) ตอนที่ไม่มีการเตือน
ระบบจะ **ปิดการใช้ IR อัตโนมัติ** + ส่ง Telegram เตือน เพื่อไม่ให้เสียงเตือนถูกปิดตลอดเวลา (OLED ขึ้น `IR:stuck`)
พอค่ากลับมาปกติ (อ่าน HIGH) จะเปิดใช้ IR ให้เองอีกครั้ง

### IR ค้าง LOW — แก้ตามลำดับ (เคสจริง 22 พ.ย. 2026: OUT=0 ตลอด ไม่เคยเป็น 1)

**วัด 3 จุดก่อน** (มัลติมิเตอร์โหมด V, หนีบ GND ที่ขา G ของบอร์ด)

| วัดที่ | ไม่มีคน | มีคน (มือบัง 3–5 ซม.) | ถ้าไม่ตรง |
|---|---|---|---|
| **VCC ของโมดูล** | 3.3V (เลี้ยง 3V3) / 4.6–5V (เลี้ยง VIN) | เท่าเดิม | 0V = สายหลุด/ไฟไม่ถึง → ข้อ 4 |
| **OUT ที่ตัวโมดูล** (ถอดสายที่ไป D7 ออกก่อนวัด) | ≈VCC | ≈0V | 0V ตลอด = **โมดูล/trimpot** (ไม่ใช่ขา D7) |
| **ขา D7** (ถอดโมดูลออกหมด) | ≈3.3V (INPUT_PULLUP) | — | ได้ 0V = ขา D7 ถูกดึงลง GND |

**ขั้นแก้ตามผลวัด**

1. **OUT ที่โมดูล = 0V ตลอด** → หมุน trimpot (pot สีน้ำเงิน) ช้า ๆ จน LED บนโมดูล *ติดตอนเอามือบัง / ดับตอนไม่มีมือ*
   ปกติหมุนทวนเข็มจนสุดก่อน แล้วค่อยหมุนเข้าช้า ๆ (ระยะทำงาน 3–15 ซม.) ·
   ถ้าหมุนสุดทั้งสองทาง LED ไม่เปลี่ยนเลย = โมดูลเสีย/โดนแสงรบกวน (แดด, หลอดฟลูออเรสเซนต์ 830 nm) → ลองในที่ร่ม
2. **OUT ที่โมดูลเปลี่ยน 0 ↔ 3.3V แต่ D7 ไม่เปลี่ยน** → สาย OUT ไม่ถึง D7 (ผิดขา / jumper หลุด / บัดกรีไม่ติด)
   D7 = GPIO13 = ขาที่ 3 นับจากล่างฝั่งขวาของ NodeMCU v2
3. **VCC ได้ 3.3V แต่ OUT ค้าง 0 ตลอด** → FC-51 หลายรุ่นต้องการ 5V: ย้าย VCC ไป **VIN** + ใส่ divider ที่ OUT (ผังด้านล่าง)
   ⚠️ ห้ามเอา OUT ระดับ 5V เข้า D7 ตรง ๆ (GPIO13 ทนได้ ~3.6V)
4. **VCC = 0V** → วัดขา 3V3 ของบอร์ด: ถ้า 3V3 ปกติแต่โมดูล 0V = สาย VCC ขาด
5. วัดครบแล้วยังไม่ผ่าน → ย้าย IR ไปขาอื่นชั่วคราว (แก้ `PIN_IR_SENSOR`) เพื่อยืนยันว่าขา D7 เสียจริง

**ไม่มีมัลติมิเตอร์ก็ทำได้** — ถอดสาย OUT ออกจาก D7 แล้วเปิดบอร์ดใหม่ รัน `03_ir_test`:
- ขึ้น `OUT=1` → ขา D7 ปกติ ปัญหาอยู่ที่โมดูล/ไฟเลี้ยง → ทำข้อ 1 หรือ 3
- ยังขึ้น `OUT=0` → ขา/สาย D7 มีปัญหา (ช็อตลง GND, ดูผิดขา, ขาเสีย) → ข้อ 2 หรือ 5

**ขา D7 อ่าน LOW ตลอด แม้ถอดโมดูลออก (เคสที่เจอจริงรอบ 2)** — ขาเป็น INPUT_PULLUP แล้วยังได้ 0
แปลว่ามีบางอย่างดึงขาลง GND อยู่ ให้ไล่ตามนี้:
1. มีสาย/อุปกรณ์ค้างต่อที่ D7 (เช่น สายเดิมของ buzzer หรือขาด ๆ อยู่) → ถอดออกให้หมด
2. วัดไฟ D7→GND ด้วยมัลติมิเตอร์ (โหมด V) ตอนเปิดเครื่อง ถ้าได้ ~0V ทั้งที่ไม่มีอะไรต่อ = ช็อตลง GND / ขาเสีย
3. ยังไม่ผ่าน → **ย้าย IR ไป A0** (ทำไว้ในโค้ดแล้ว, ดูหัวข้อถัดไป) เพื่อยืนยันว่าขา D7 เสียจริง

### ย้าย IR จาก D7 ไป A0 (ตั้งค่าเริ่มต้นไว้แล้ว 22 พ.ย. 2026)

สาเหตุที่เลือก A0: **ไม่ใช่ขา strapping** → ต่อสายค้าง LOW/HIGH ยังบูตและแฟลชได้เสมอ (D7/GPIO13 ไม่มีปัญหานี้ แต่ถ้าขาเสียก็ต้องย้ายอยู่ดี)

| ที่ต้องทำ | ค่า |
|---|---|
| สาย | ถอด OUT จาก **D7** → ต่อเข้า **A0** (VCC/GND คงเดิม) |
| `config.h` (medbox) | `PIN_IR_SENSOR A0` + `IR_USE_ANALOG 1` + `IR_ANALOG_THRESHOLD 512` |
| `01_selftest` / `03_ir_test` | มี 3 บรรทัดเดียวกันด้านบนสุดของไฟล์ |
| กลับไป D7 | `PIN_IR_SENSOR D7` + `IR_USE_ANALOG 0` |

- ในสเก็ตช์ `03_ir_test` จะพิมพ์ **`A0=ค่ายิบย่อย`** ทุกบรรทัด: `A0=0` = ไม่มีสัญญาณเข้าขาเลย (OUT ไม่ได้ต่อ/ไม่ได้ขับ HIGH), `A0≈1023` = OUT ขับ HIGH (ปกติ), บังมือแล้วค่าตกไป ~0 = ตรวจพบ
- A0 เป็น ADC: **ไม่มี pull-up ภายใน** และรับได้ไม่เกิน ~3.3V — ถ้าเลี้ยงโมดูล 5V ต้องมี divider 1k/2k ก่อนเข้า A0
- ค่าที่จุดกลาง (เช่น 300–700) = สัญญาณอ่อน/มี noise → หมุน trimpot หรือตรวจ GND ร่วม
- **ค่าย่านปกติ (วัดจริง 22 พ.ย. 2026):** A0 ที่ไม่มีอะไรต่อ = **10–20** (ลอยลงต่ำ) → ถ้าเห็นค่านี้แสดงว่ายังไม่ได้ย้ายสาย OUT มา A0; ถ้าย้ายแล้วและโมดูลขับ HIGH ควรได้ ~**1000+**

### ทดสอบ/ปรับ IR ให้ผ่าน — `firmware/03_ir_test`

สเก็ตช์นี้พิมพ์ค่าขา IR ต่อเนื่อง (ทุก 0.5 วิ) + นับจำนวนครั้งที่ตรวจพบ + สรุปว่าผ่านหรือไม่
ใช้หมุน trimpot ได้แม่นกว่า `01_selftest` ที่ทดสอบแค่ 10 วิ (ตอนนี้ขา IR = **A0** ตามหัวข้อด้านบน)

```sh
./scripts/upload.sh irtest              # ใน Flatpak: flatpak-spawn --host ./scripts/upload.sh irtest
./scripts/monitor.sh /dev/ttyUSB0 115200
```

คำสั่ง (พิมพ์ 1 ตัวอักษร ไม่ต้อง Enter): `p` หยุด/เริ่มพิมพ์ · `r` รีเซ็ตตัวนับ · `b` เปิด/ปิด beep ·
`i` สลับขั้ว active LOW/HIGH · `s` สรุป · `h` เมนู

หน้าจอเมื่อ **ผ่าน**:

```
=== MedBox: IR sensor test (A0 / analog) ===
  ต่อ: VCC->3V3 (หรือ VIN 5V)  GND->G  OUT->A0
  ไม่มี pull-up ภายใน A0 -> ถ้า OUT ลอย ค่าจะอ่านได้ราว 0 = LOW
  logic: active LOW (ไม่มีคน=HIGH) | debounce 120 ms
  ค่าตอนบูต OUT=1 (A0=1023) -> อ่านว่า "ว่าง" (ปกติ)
[   1.53s] A0=   6 OUT=0 LOW  state=มีคน  detect=1 low= 0.1s ( 2%)
[   1.61s] A0=1023 OUT=1 HIGH state=ว่าง  detect=1 low= 0.1s ( 1%)
[   2.74s] A0=   5 OUT=0 LOW  state=มีคน  detect=2 low= 0.2s ( 2%)
---------------- สรุป ----------------
 เวลาทดสอบ 12.4 วิ | OUT=LOW 2.1 วิ | OUT=HIGH 10.3 วิ
 ตรวจพบ 2 ครั้ง | ปล่อย 2 ครั้ง | เคยเห็น LOW=1 HIGH=1
 ผล: ผ่าน [OK] — เซนเซอร์ตอบสนอง ใช้ปิดเสียงเตือนได้
```

**ถ้าไม่ผ่าน — ไล่ตามอาการ**

| อาการในสเก็ตช์ | สาเหตุ | แก้ |
|---|---|---|
| `OUT ค้าง LOW ตลอด` + `A0=0` | ไม่มีสัญญาณเข้าขาเลย (OUT ไม่ได้ต่อ / โมดูลไม่ได้ขับ HIGH) | ตรวจสาย OUT→A0, GND ร่วม, VCC มีไฟ |
| `OUT ค้าง LOW ตลอด` + `A0` สูงแต่ < 512 | ไฟเลี้ยงไม่พอ (FC-51 ออกแบบมาสำหรับ 5V) | เลี้ยง 5V จาก **VIN** + divider 1k/2k ก่อนเข้า A0 |
| `ไม่เห็นการเปลี่ยนระดับเลย` | OUT ผิดขา / บังไม่ตรงด้านหน้า / trimpot ไกลเกิน | OUT ต้องเข้าขา IR ที่ตั้งไว้ (**A0**), บังตรงแนว LED คู่, หมุน trimpot โดยดู LED บนโมดูล |
| ค่าตอนบูต = 0 แต่บังแล้วเป็น 1 | โมดูลกลับขั้ว (active HIGH) | กด `i` หรือตั้ง `IR_ACTIVE_LOW false` ใน `config.h` |

**divider ตอนเลี้ยง 5V** (A0 รับได้ไม่เกิน ~3.3V):

```
OUT --[1k]--+-- A0
            |
          [2k]
            |
           GND          5V x 2k/(1k+2k) = 3.3V
```

**เช็กลิสต์ "IR ผ่านแล้ว"** (ครบ 7 ข้อ = ติ๊กงานในหัวข้อสถานะได้)

1. ไม่มีคน: OUT ≈ 3.2V, บูตขึ้น `idle=1`
2. เอามือบัง 3–5 ซม.: OUT ≈ 0V, ขึ้น `>>> ตรวจพบ`
3. เอามือออก: กลับเป็น 1 และขึ้น `<<< ปล่อยแล้ว`
4. กด `s`: ได้ `ผล: ผ่าน [OK]`
5. `01_selftest` ข้อ [4/7]: `idle=1` + `IR -> LOW` + สรุป `IR : OK`
6. medbox: สั่ง `ทดสอบ` ใน Telegram → โบกมือ → OLED `IR:person  MUTED` + event `ir_present`
7. ถอยมือ 5 วิ → เตือนกลับมา (rearm) และบังค้าง 2 นาทีตอนไม่เตือน → ต้องได้ event `ir_stuck`

### Buzzer (D8): ต่ออะไรกับอะไร

firmware ใช้ `tone(D8, 2300 Hz)` / `noTone(D8)` → ใช้ได้ทั้งบัซเซอร์ active และ passive
ถ้าโมดูลเป็นแบบ **trigger ด้วย LOW** ให้ตั้ง `#define BUZZER_ACTIVE_LOW 1` ใน `config.h`
(ตอนเงียบ firmware จะขับ D8 เป็น HIGH แทนปล่อย LOW)

| ชนิด | ต่อสาย |
|---|---|
| **2 ขา** (+/− ไม่มีวงจร) | `+` (แดง/ขายาว) → **D8** · `−` (ดำ/ขาสั้น) → **GND** |
| **โมดูล 3 ขา** VCC/GND/I-O — **passive 5V** | VCC → **VIN (5V)** · GND → **G** · I-O → **D8** |
| กระแสเกิน 20 mA (บัซเซอร์เปล่า) | S8050: `D8 →[1k]→ B`, `C → − บัซเซอร์`, `E → GND`, `+ → 3V3` |

⚠️ **ห้ามต่อ `+ → 3V3/5V`, `− → D8`** — `noTone()` ปล่อย D8 เป็น LOW = บัซเซอร์จะดังตลอดและดังตั้งแต่บูต
(ต้องต่อแบบ `+` เข้า D8, `−` ลง GND เท่านั้น)

- D8 = GPIO15 มี pull-down บนบอร์ด → บูตแล้วเงียบสนิท
- โมดูล 3 ขาที่ trigger ด้วย LOW ให้ใช้ TR ตามรูปเป็นตัวกลับขั้ว
- **passive buzzer ต้องได้ความถี่** — firmware ส่ง 2300 Hz ให้แล้ว (`BUZZER_FREQ_HZ`); ถ้าเสียงเบาให้ลอง 2700 / 4000 Hz
- ก่อนต่อ I-O เข้า D8 ให้วัด I-O เทียบ GND: ได้ ~5V = มี pull-up 5V → เลี้ยงโมดูลที่ 3V3 หรือใช้ level shifter
- ทดสอบ: `01_selftest` ข้อ [5/7] beep 3 ครั้ง (2000 Hz × 180 ms) + LED D4 ติด

### 🔊 เสียงดังไม่หยุด — หยุดก่อน แล้วค่อยแก้ (2 นาที)

**ขั้น 1 — เงียบเดี๋ยวนี้ (5 วินาที, ไม่ต้องแฟลช)**
ถอดสาย **I-O ของโมดูลบัซเซอร์ออกจาก D8** (เหลือ VCC/GND ไว้) — หรือถอด **VCC** ของโมดูล
บอร์ดยังรันปกติ แค่ไม่มีเสียง · ถ้าถอด I-O แล้ว**ยังดัง** = สาย I-O ไม่ได้อยู่ที่ D8 → ไล่สายที่เหลือทีละเส้น

> ⚠️ ถ้าอัปโหลดไม่ขึ้น (`Connecting........_____` แล้ว `Failed to connect`) ให้ถอด I-O ออกจาก D8 **ก่อน**
> เพราะ D8 = GPIO15 ต้องเป็น **LOW ตอนบูต** — ถ้าโมดูลดึงขานี้ขึ้น HIGH (หรือมี pull-up 5V ในตัว) บอร์ดจะเข้ายัง bootloader ไม่ได้
> (`/dev/ttyUSB0` ว่าง ไม่มีโปรแกรมอื่นถือพอร์ต แต่อัปโหลดไม่ผ่าน = อาการนี้เกือบ 100%)

**ขั้น 2 — หา "ขั้ว" ของโมดูลด้วยสเก็ตช์ `04_buzzer_test`** (บูตมาแล้วเงียบก่อนเสมอ)

```sh
flatpak-spawn --host ./scripts/upload.sh buzzertest        # ใน Flatpak; ปกติ: ./scripts/upload.sh buzzertest
python3 scripts/serial_reset_cap.py /dev/ttyUSB0 115200 12 /tmp/buzz.log   # ดู log
```

| เห็นอะไร | แปลว่า | แก้อะไร |
|---|---|---|
| เสียง**หยุดทันที**ที่แฟลชเสร็จ (บูตมา D8=HIGH) | โมดูล trigger ด้วย **LOW** | `config.h` → `#define BUZZER_ACTIVE_LOW 1` → `./scripts/upload.sh medbox` |
| ยังดังค้างตอนบูต | โมดูล trigger ด้วย **HIGH** | พิมพ์ `1` ใน Serial → ถ้าเงียบ แปลว่าค่า 0 ถูกแล้ว = ปัญหาอยู่ที่ขั้น 3 |
| เงียบทั้ง `0` และ `1` | ไม่มีไฟ/ไม่ครบวงจร | VCC ต้องมาจาก **VIN (5V)** ไม่ใช่ 3V3 · I-O ต้องถึง D8 · GND ต้องร่วม |
| ดังทั้ง `0` และ `1` | I-O ช็อตลง GND/VCC หรือโมดูลเสีย | ถอด I-O ออกจาก D8 แล้วลองใหม่/เปลี่ยนโมดูล |

คำสั่งในสเก็ตช์: `0`=D8 HIGH · `1`=D8 LOW · `t`=tone 2300 Hz · `a`=สลับ HIGH/LOW ทุก 2 วิ (ฟังว่าตอนไหนเงียบ) ·
`f`=เปลี่ยนความถี่ 2300/2700/4000 · `s`=สถานะ · `h`=เมนู

**ขั้น 3 — ถ้ายังดังค้างแม้ไม่มีมื้อเตือน** ให้แยกว่าเป็น "เสียงตามระบบ" หรือ "ฮาร์ดแวร์":
- Serial/Telegram ขึ้นสถานะ `REMIND` / `WAIT_RESPONSE` = **ดังถูกต้องตามเวลาเตือน** → ปิดด้วยตาราง "หยุดเสียงเตือน" ด้านล่าง
- firmware เรียก `buzzer(false)` แล้วแต่ยังดัง = ขาที่ต่อไม่ใช่ D8 จริง หรือมีไฟค้างจากโมดูลเอง (ใช้ `BUZZER_ACTIVE_LOW`)

**สิ่งที่แก้ในโค้ดแล้ว (22 พ.ย. 2026)**
- `config.h`: `BUZZER_ACTIVE_LOW` (0 = ดังเมื่อ HIGH, 1 = โมดูล LOW-trigger) — `buzzer(false)` ขับ D8 ตามขั้วที่ตั้ง
- `01_selftest` + `03_ir_test`: มีสวิตช์เดียวกันผ่าน `buzzerIdle()` (ถ้าดังไม่หยุด ให้ตั้ง `1` ในสเก็ตช์นั้นด้วย)
- สเก็ตช์ใหม่ `firmware/04_buzzer_test`: บูตมาเงียบ + หาขั้วได้ใน 1 นาที (ไม่ต้องเดา)

### หยุดเสียงเตือน (ตอนกำลังดัง) — ทำอะไรได้บ้าง

เสียงเป็น tone ค้าง (2300 Hz) + LED D4 กะพริบทุก 400 ms จนกว่าจะมีคนตอบรับ — จบได้ด้วย:

| # | วิธี | ผลที่ตามมา |
|---|---|---|
| 1 | **Telegram พิมพ์ `snooze` / `เลื่อน`** (แนะนำตอนเทส) | เงียบทันที + เลื่อน 15 นาที + **ไม่ตัดยา** (นับ snooze 1 ครั้ง) |
| 2 | Telegram พิมพ์ `รับยา` / `taken` | เงียบทันที → เข้าโหมดสแกนหน้า (ถ้ายังไม่ตั้ง `CAM_NODE_URL` = ผ่านทันที) → **ตัดยา 1 เม็ด** |
| 3 | กดปุ่ม **รับยา (D0)** | เหมือนข้อ 2 (ต้องต่อปุ่ม + R 10k แล้ว) |
| 4 | กดปุ่ม **Snooze (D3)** | เหมือนข้อ 1 |
| 5 | ยืนหน้ากล่องให้ IR (D7) เห็นคน | เงียบชั่วคราว `irSilenced` (OLED `IR:person  MUTED`) · ถอยออก 5 วิ (`IR_REARM_MS`) = เตือนกลับมา — **ใช้ได้หลัง IR ผ่านเท่านั้น** |
| 6 | ปล่อยไว้จนครบ `RESPONSE_TIMEOUT_MS` = **15 นาที** | ระบบปิดเสียงเอง + `markMissed()` + ตัดยา 1 เม็ด + Telegram "ลืมกินยา" |

- ระหว่างเตือน ระบบส่ง Telegram **เตือนซ้ำทุก 3 นาที** (`REPEAT_REMIND_MS`)
- เงียบเดี๋ยวนี้แบบไม่แตะตรรกะ: กด **RST** หรือถอด USB (ไม่บันทึกอะไร; มื้อนั้นจะไม่เตือนซ้ำ)
- ไล่วงจรอยู่: ถอด **VCC ของโมดูลบัซเซอร์** = เงียบแน่นอน
- ถ้าดังค้างตลอดแม้ไม่มีมื้อเตือน → ต่อสายผิดแบบ sink (`−` → D8) หรือโมดูลเป็น active-LOW ไม่ใช่บั๊ก firmware
- `03_ir_test`: กด `b` เปิด/ปิด beep · `01_selftest`: beep 3 ครั้ง (180 ms) แล้วจบเอง

### เวลา (หลังเปลี่ยนถ่าน RTC)

- ตอนบูต: ต่อ WiFi → `configTime()` → อ่าน NTP → `rtc.adjust()` เขียนลง DS3231 (เวลาไทย UTC+7)
- ถ้า RTC ยังไม่ได้ตั้ง (ปี < 2024) ระบบจะใช้เวลา NTP แทน + แจ้ง Telegram + log `time_invalid`
- ระหว่างทำงาน: ซิงค์ NTP ซ้ำทุก 6 ชั่วโมงแบบไม่บล็อก (`ntpResyncTick()`)
- เช็กเวลาจาก Telegram: พิมพ์ `เวลา` หรือ `time` → บอทตอบเวลาปัจจุบันของกล่อง

### คาลิเบรต load cell

```sh
./scripts/upload.sh calibrate            # คอมไพล์ + อัปโหลด (ค่าเริ่มต้น /dev/ttyUSB0)
~/.local/bin/arduino-cli monitor -p /dev/ttyUSB0 -c baudrate=115200
# เปิด Serial Monitor 115200 (line ending = Newline) แล้วทำตามเมนู
#   t          -> tare ตอนถาดว่าง
#   w 100      -> ตั้งน้ำหนักอ้างอิง 100 g
#   c          -> คาลิเบรต (วางตุ้ม 100 g อยู่บนถาด)
#   p 10       -> วางยา 10 เม็ด -> ได้น้ำหนักต่อเม็ด
# แล้วคัดลอกค่าลง config.h: LOADCELL_CALIBRATION / PILL_WEIGHT_G / EMPTY_TRAY_WEIGHT_G 0.0
```

## ติดตั้ง toolchain (เครื่องใหม่ / หลังลง OS ใหม่)

toolchain ชุดเดิม (`/opt/arduino-ide/...`) หายไปแล้ว — ตอนนี้ติดตั้งใหม่ทั้งหมดลง **home ของผู้ใช้** ไม่ต้องใช้ sudo:

```sh
cd ~/Documents/projects/โครงงาน
./scripts/install_toolchain.sh

# ใส่ PATH (ครั้งเดียว) เพื่อเรียก arduino-cli/node/npm ได้ทุกที่
echo 'export PATH=$HOME/.local/bin:$PATH' >> ~/.bashrc && source ~/.bashrc
```

สิ่งที่สคริปต์ติดตั้งให้:

| ของ | เวอร์ชัน | ที่อยู่ |
|---|---|---|
| arduino-cli | 1.6.0 | `~/.local/bin/arduino-cli` |
| core esp8266 | 3.1.2 | `~/.arduino15/packages/esp8266` |
| core esp32 | 3.3.12 | `~/.arduino15/packages/esp32` |
| HX711 / RTClib / SSD1306 / GFX / ArduinoJson | 0.6.6 / 2.1.4 / 2.5.17 / 1.13.0 / 7.4.3 | `~/Arduino/libraries` |
| esp32-camera | git (Espressif) | `~/Arduino/libraries/esp32-camera` (โคลนเอง เพราะไม่อยู่ใน Library Manager) |
| Node.js LTS | v26.13.1 | `~/.local/node` (+ symlink ใน `~/.local/bin`) |

### ค่าลับ: `secrets.h` (ไม่เข้า git)

WiFi password / Telegram token / ที่อยู่ backend ย้ายออกจาก `config.h` ไปอยู่ไฟล์ `secrets.h` ที่ถูก `.gitignore` ไว้:

```sh
cp firmware/esp8266_medbox/secrets.h.example firmware/esp8266_medbox/secrets.h
cp firmware/esp32cam_node/secrets.h.example   firmware/esp32cam_node/secrets.h
# แก้ค่าใน secrets.h แล้ว build/อัปโหลดตามปกติ (config.h มี #if __has_include("secrets.h"))
```

ถ้าไม่มี `secrets.h` โค้ดยังคอมไพล์ผ่าน แต่จะไม่ส่ง Telegram / ไม่ยิง backend (ปลอดภัยกว่าเผลอ commit token)

### คอมไพล์ / อัปโหลด

```sh
./scripts/build_all.sh            # คอมไพล์ทุกสเก็ตช์ (esp8266 5 ตัว + esp32-cam)
./scripts/build_all.sh esp8266    # เฉพาะ esp8266
./scripts/build_all.sh esp32      # เฉพาะ ESP32-CAM

./scripts/upload.sh selftest      # 01_selftest
./scripts/upload.sh calibrate     # 02_calibrate_hx711
./scripts/upload.sh irtest        # 03_ir_test (ทดสอบ/ปรับ IR D7)
./scripts/upload.sh buzzertest    # 04_buzzer_test (หาขั้ว D8 / สั่งเงียบ)
./scripts/upload.sh medbox        # esp8266_medbox
./scripts/upload.sh cam           # esp32cam_node (ต้อง jumper GPIO0->GND)
```

> `/dev/ttyUSB0` เป็นของกลุ่ม `uucp` — ถ้าอัปโหลดไม่ได้ให้ `sudo usermod -aG uucp $USER` แล้ว logout/login ใหม่

### อ่าน Serial (สำคัญถ้าใช้ VS Code แบบ Flatpak)

```sh
./scripts/monitor.sh              # baude 115200 อัตโนมัติ (สลับไป host ให้เองถ้าอยู่ใน Flatpak)
./scripts/monitor.sh /dev/ttyUSB0 115200
```

**กับดักที่เจอจริงตอนทดสอบ**
- ใน Flatpak `/tmp` เป็น private → ไฟล์ที่ process ฝั่ง host เขียน (`> /tmp/x.log`) มองไม่เห็นจากใน sandbox ให้เขียนลง `$HOME` แทน
- `arduino-cli upload/monitor` ใน sandbox เปิดพอร์ตไม่ได้ → ต้องเรียกผ่าน `flatpak-spawn --host` (สคริปต์ `monitor.sh`/`upload.sh` แจ้งเตือนไว้แล้ว)
- ถ้าสั่งงานยาว ๆ ใน background ให้ใช้ `setsid nohup ...` ไม่งั้นพอ terminal ปิดจะโดน SIGHUP (แฟลชค้างกลางทาง rc=129)
- DTR/RTS ของโมดูล FTDI บางตัวกลับขั้ว → ถ้าอยากรีเซ็ตบอร์ดเพื่อจับ log ตั้งแต่ boot ต้องลองทั้ง `dtr=0/1` (ตัวรีเซ็ตที่ใช้ตอนทดสอบเขียนด้วย stdlib ไว้ที่ `scripts/serial_reset_cap.py`)


## เริ่มใช้งาน

```sh
# 0) ตรวจทั้งโปรเจกต์ในคำสั่งเดียว (แนะนำให้รันก่อนส่งงาน/ก่อนเดโม)
./scripts/check_all.sh            # ครบ: ตัวรู้จำใบหน้า + เทสต์ backend + คอมไพล์ 4 สเก็ตช์
./scripts/check_all.sh --quick    # เร็ว: ข้ามการคอมไพล์

# 1) ทดสอบฮาร์ดแวร์ก่อน (สำคัญที่สุด)
./scripts/upload.sh selftest
~/.local/bin/arduino-cli monitor -p /dev/ttyUSB0 -c baudrate=115200

# 2) คาลิเบรต load cell (ทำครั้งเดียว) แล้วคัดลอกค่าลง config.h
./scripts/upload.sh calibrate

# 3) ตั้ง WiFi/Telegram ใน firmware/esp8266_medbox/secrets.h แล้วอัปโหลด
./scripts/upload.sh medbox

# 4) backend (optional) — ตั้ง BACKEND_URL ใน secrets.h เป็น http://<ip เครื่องนี้>:3000/api/events
node backend/server.js

# 5) ระบบสแกนใบหน้า (ทำครั้งเดียว) — ติดตั้ง OpenCV แล้วลงทะเบียนใบหน้าผู้สูงอายุ
python3 -m pip install --user opencv-contrib-python-headless numpy
python3 scripts/face_recog.py selftest                       # ต้องได้ {"ok": true, ...}
#    วิธีง่ายสุด: เปิด http://localhost:3000/enroll ในเบราว์เซอร์ ใส่ชื่อ กด "เปิดกล้อง" แล้ว "ถ่าย + ลงทะเบียน"
#    หรือจะใช้ curl ก็ได้:
curl --data-binary @ยาย.jpg "http://127.0.0.1:3000/api/face/enroll?name=ยาย"
python3 scripts/face_recog.py info                           # ดูรายชื่อที่ลงทะเบียนแล้ว

# 6) เทสต์ backend โดยไม่ต้องมีฮาร์ดแวร์ (22 เทสต์)
node --test backend/test.js
```

## ระบบสแกนใบหน้า (OpenCV LBPH)

เดิม `/api/face/verify` เป็นแค่ตัวรับภาพที่ตอบ `match:false` เสมอ ตอนนี้ **ทำงานจริงแล้ว**
โดยไม่ต้องใช้ cloud และไม่ต้อง compile dlib:

```
ESP8266 medbox --GET /verify--> ESP32-CAM (ถ่ายภาพ) --POST JPEG--> backend /api/face/verify
                                                                        |
                                                          scripts/face_recog.py (LBPH)
                                                                        |
                                                    {match, name, confidence} -> กล่องตัดสินใจ
```

| ส่วน | รายละเอียด |
|------|-----------|
| อัลกอริทึม | Haar cascade หาหน้า → ครอป 100×100 เทา → equalizeHist → `cv2.face.LBPHFaceRecognizer` |
| การเทรน | เทรนใหม่ทุกครั้งที่เรียก (ชุดภาพเล็ก ใช้เวลา ~0.1 วิ) ไม่ต้องมีขั้นตอน build model |
| ข้อมูล | `backend/data/faces/enrolled/<ชื่อ>/001.pgm` (ใบหน้าที่ครอปแล้ว) + ภาพดิบทุกครั้งที่สแกน |
| เกณฑ์ผ่าน | ระยะ LBPH ≤ 70 (ปรับได้ `FACE_THRESHOLD=60 node backend/server.js` หรือ `--threshold`) |
| ถ้าไม่มี OpenCV | ตอบ **501** พร้อมเหตุผล (ไม่แกล้งตอบผ่าน) — ระบบยังเดินต่อได้ด้วยปุ่ม |

### API ที่เพิ่ม

| Method | Path | ใช้ทำอะไร |
|--------|------|-----------|
| POST | `/api/face/enroll?name=ยาย` | body = ภาพ JPEG/PNG → ครอปหน้าเก็บเป็นตัวอย่าง (ทำซ้ำได้หลายรูป) |
| POST | `/api/face/verify` | body = ภาพจากกล้อง → `{match, name, confidence, threshold, savedAs}` |
| GET | `/api/face/enrolled` | รายชื่อ + จำนวนตัวอย่างของแต่ละคน |
| GET | `/enroll` | **หน้าลงทะเบียน/ทดสอบใบหน้าผ่านเบราว์เซอร์** (ใช้กล้องเว็บแคม หรืออัปโหลด/ถ่ายจากมือถือ) |
| GET | `/api/health` | เพิ่ม `face: {recognizer, scriptFound, enrolled, samples, threshold}` |

### ผลทดสอบจริง (22 พ.ย. 2026)

| สถานการณ์ | ผล |
|-----------|-----|
| ลงทะเบียน 2 รูป (คนเดียวกัน คนละภาพ) | `{"ok":true,"samples":2}` |
| ลงทะเบียนผ่านหน้าเว็บ `/enroll` (เว็บแคม/อัปโหลด) | ใช้ `getUserMedia` → ส่งภาพเข้า API เดียวกันได้ทันที |
| สแกนภาพที่ลงทะเบียนไว้ | `match:true, name:"obama", confidence:0.0` |
| สแกนใบหน้าคนอื่น | `match:false, nearest:"obama", confidence:101.2` (> 70) |
| ภาพที่ไม่มีใบหน้า | `match:false, reason:"ไม่พบใบหน้าในภาพ"` |
| ภาพเสีย/อ่านไม่ได้ | HTTP 501 `face recognizer unavailable` + เก็บภาพไว้ตรวจ |
| `node --test backend/test.js` | **ผ่าน 22/22** |

### รายงานย้อนหลัง (`/report`)

| Method | Path | ใช้ทำอะไร |
|--------|------|-----------|
| GET | `/api/report?from=YYYY-MM-DD&to=YYYY-MM-DD` | สรุปรายวันในช่วงวันที่ + `totals` + `adherence` (กิน ÷ (กิน+ลืม) เป็น %) |
| GET | `/api/report.csv?from=&to=` | รายงานเดียวกันเป็นไฟล์ CSV (มี BOM ให้ Excel อ่านไทยได้) |
| GET | `/report` | หน้าเว็บรายงาน: เลือกช่วงวันที่, การ์ดสรุป, ตารางรายวัน + แถบสัดส่วน |

ค่าเริ่มต้นเมื่อไม่ใส่วันที่ = **7 วันล่าสุด** · ถ้ารูปแบบวันที่ผิดตอบ 400 · ช่วงยาวสุด 400 วัน
หน้า dashboard มีลิงก์ไปทั้ง `/enroll`, `/report` และ `/schedule` แล้ว

### ปรับตารางยาจากเว็บ (`/schedule`) — ไม่ต้องแฟลชใหม่

| Method | Path | ใช้ทำอะไร |
|--------|------|-----------|
| GET | `/api/schedule` | อ่านตารางยาที่บันทึกไว้ `{ok, count, schedule:[{hour,minute,label}], source, updatedAt}` |
| POST | `/api/schedule` | บันทึกตารางใหม่ (body = `{"schedule":[...]}`) — เรียงเวลาให้, กันเวลาซ้ำ, สูงสุด 8 มื้อ |
| POST | `/api/schedule/reset` | คืนค่าเริ่มต้น 08:00 / 12:00 / 18:00 |
| GET | `/schedule` | หน้าเว็บแก้ตาราง (เพิ่ม/ลบมื้อ, เวลา, ชื่อมื้อ, ปุ่มคืนค่า, แสดงมื้อถัดไป) |

**กล่องยาดึงตารางเอง 3 จังหวะ** — ตอนบูต, ทุก 10 นาที (`SCHEDULE_REFRESH_MS`), และเมื่อพิมพ์ `ตาราง` ใน Telegram
ถ้าดึงไม่ได้ (WiFi หลุด/เซิร์ฟเวอร์ปิด) จะใช้ `DOSE_SCHEDULE_DEFAULT` ใน `config.h` ต่อ ไม่ลบตารางเดิมทิ้ง

> ข้อจำกัด: มื้อสูงสุด **8 มื้อ/วัน** · `label` ยาวสุด 19 ตัวอักษร และควรเป็นอักษรอังกฤษ/ตัวเลข
> เพราะจอ OLED แสดงภาษาไทยไม่ได้ (Telegram/Dashboard แสดงไทยได้ตามปกติ)
> ที่อยู่ที่ใช้ดึง = `SCHEDULE_URL` ถ้าไม่ได้ตั้ง จะตัด `/api/...` ออกจาก `BACKEND_URL` แล้วต่อ `/api/schedule`

## โหมดเดโม + คำสั่ง Telegram

### `DEMO_MODE` (ใน `config.h`)

| ค่า | เตือนซ้ำ | รอตอบก่อนถือว่าลืม | Snooze |
|-----|---------|--------------------|--------|
| `false` (ปกติ) | 3 นาที | 15 นาที | 15 นาที |
| `true` (เดโม) | 30 วินาที | 2 นาที | 1 นาที |

### คำสั่งที่พิมพ์ในแชท Telegram (ทำงานสองทางแล้ว)

| คำสั่ง | ผล |
|--------|-----|
| `รับยา` / `taken` | ยืนยันว่ากินยาแล้ว (เข้าสู่ขั้นสแกนหน้า) |
| `snooze` / `เลื่อน` | เลื่อนเตือนออกไปตาม `SNOOZE_MINUTES` |
| `เวลา` / `time` | ตอบเวลาปัจจุบันจาก RTC + เตือนถ้ายังไม่ซิงค์ NTP |
| `สถานะ` / `status` | สรุปสถานะ, ยาคงเหลือ, สถิติวันนี้, WiFi, IR, โหมดเดโม |
| `ทดสอบ` / `test` | **เริ่มการเตือนทันที** (ใช้สาธิตโดยไม่ต้องรอถึงเวลา) |
| `ตาราง` / `schedule` | แสดงตารางยาที่ใช้อยู่ + **ดึงตารางใหม่จากเซิร์ฟเวอร์ทันที** |
| `ช่วย` / `help` / `เมนู` | แสดงรายการคำสั่งทั้งหมด |

> คำสั่งทั้งหมดถูกกรองด้วย `TELEGRAM_CHAT_ID` — แชทอื่นสั่งงานไม่ได้

## สถานะงาน

- [x] ตรวจบอร์ด + ติดตั้ง toolchain (esp8266 3.1.2, HX711, RTClib, SSD1306, GFX, ArduinoJson)
- [x] **กู้ toolchain ที่หายไป**: arduino-cli 1.6.0 + core esp32 3.3.12 + esp32-camera + Node v26.13.1 ลง `~/.local` (ทำซ้ำได้ด้วย `scripts/install_toolchain.sh`)
- [x] **คอมไพล์ผ่านทั้ง 4 สเก็ตช์** ด้วย `scripts/build_all.sh` (esp8266 ×3 + esp32-cam 1,030,221 B / 32%)
- [x] แก้ ESP32-CAM ที่คอมไพล์ไม่ผ่าน (ขาด `#include <HTTPClient.h>`) + ย้าย WiFi/URL ไป `config.h`/`secrets.h`
- [x] แยกค่าลับออกจาก git (`secrets.h` + `.gitignore`) และ `git init` เก็บประวัติงานไว้แล้ว
- [x] เทสต์ backend อัตโนมัติ (`node --test backend/test.js`) ผ่านทั้งหมด — ปัจจุบัน **22 เคส**
- [x] sketch ทดสอบฮาร์ดแวร์ + หาขา I2C อัตโนมัติ (แฟลชจริงแล้ว: I2C/OLED/RTC/WiFi ผ่าน)
- [x] **แฟลชขึ้นบอร์ดจริงได้แล้ว** (`arduino-cli` ผ่าน `flatpak-spawn --host`) — selftest + medbox ผ่านทั้งคู่
- [x] **ยืนยัน HX711 บนบอร์ดจริง** (DT=D5/SCK=D6, raw แปรผันตามน้ำหนัก) — เหลือคาลิเบรต
- [x] **ยืนยัน Telegram ขาออก** (`sendMessage -> 200` ตอนบูต) + NTP → RTC ตรงเวลาไทย
- [x] เพิ่ม `scripts/monitor.sh` (อ่าน Serial ได้ทั้งใน/นอก Flatpak) + `scripts/serial_reset_cap.py` (จับ log ตั้งแต่ boot แบบไม่ต้องใช้ pyserial)

- [x] เฟิร์มแวร์หลักตาม flowchart.txt (ตารางยา, snooze 15 นาที, เตือนซ้ำ 3 นาที, timeout, หักยา, สรุปรายวัน)
- [x] โหนดกล้อง ESP32-CAM (ต้องแฟลชแยกบอร์ด)
- [x] backend REST ขนาดเล็ก (ทดสอบแล้ว: POST /api/events, GET /api/state, หน้าเว็บ, /api/face/verify)
- [x] IR sensor: ปิดเสียงเตือนเมื่อมีคนมาหน้ากล่อง + กลับมาเตือนเมื่อคนออก + log/Telegram/OLED
- [x] เวลา: NTP → RTC ตอนบูต + ซิงค์ซ้ำทุก 6 ชม. + ตรวจ RTC ที่ยังไม่ตั้ง (ปี < 2024)
- [x] สเก็ตช์คาลิเบรต HX711 (`02_calibrate_hx711`) + คอมไพล์ผ่าน
- [x] สเก็ตช์ `03_ir_test` ปรับ/ทดสอบ IR D7 (พิมพ์สถานะทุก 0.5 วิ, นับครั้งที่ตรวจพบ, สรุปผ่าน/ไม่ผ่าน, คำสั่ง p/r/b/i/s/h)
- [ ] ยืนยัน HX711 บนบอร์ดจริง แล้วคาลิเบรตด้วยน้ำหนักมาตรฐาน
- [x] Buzzer ที่ **D8** — ต่อแล้ว (โมดูล passive 5V: VCC→VIN, GND→G, I-O→D8) และ **ได้ยินเสียงยืนยัน 22 พ.ย. 2026**
- [x] สเก็ตช์ `04_buzzer_test` (บูตมาเงียบ + หาขั้ว HIGH/LOW ทีละคำสั่ง) + `BUZZER_ACTIVE_LOW` ใน `config.h`/selftest/irtest
- [ ] ยืนยัน "ขั้ว" ของโมดูลบัซเซอร์ด้วย `./scripts/upload.sh buzzertest` แล้วตั้ง `BUZZER_ACTIVE_LOW` ให้ตรง (ถ้าเสียงดังไม่หยุด)
- [ ] IR sensor ที่ **D7** — ต่อสายแล้ว (VCC→3V3, GND→G, OUT→D7) แต่ **OUT ยังค้าง LOW**:
      ต้องเลี้ยง 5V (+divider 1k/2k) หรือหมุน trimpot แล้วรัน `./scripts/upload.sh irtest` ให้ได้ "ผล: ผ่าน [OK]" ก่อน
      (ไล่ตามหัวข้อ "IR ค้าง LOW — แก้ตามลำดับ" ด้านบน; จากนั้นรัน `01_selftest` ข้อ [4/7] ซ้ำเพื่อเก็บ log เป็นหลักฐาน)
- [ ] ต่อปุ่ม 2 ตัว (D0 + R 10k pull-up, D3) แล้วกดทดสอบซ้ำ
- [ ] ทดสอบ Telegram สองทาง (แจ้งเตือนออก + พิมพ์ "รับยา"/"เวลา" เข้า)
  → **โค้ดเสร็จแล้ว** (`tgPoll()` + คำสั่ง ทดสอบ/สถานะ/ช่วย) เหลือกดทดสอบบนบอร์ดจริง
- [x] **ระบบสแกนใบหน้าจริง** ที่ backend: `scripts/face_recog.py` (OpenCV LBPH) + `/api/face/enroll`
  + `/api/face/verify` ตอบ `match` จริง (ทดสอบแล้ว: คนเดิมผ่าน / คนอื่นไม่ผ่าน)
- [x] **โหมดเดโม** `DEMO_MODE` ใน config.h (ย่นเวลาเตือนซ้ำ/timeout/snooze สำหรับสาธิต)
- [x] **คำสั่ง Telegram ขาเข้า** ครบ: รับยา, snooze, เวลา, สถานะ, ทดสอบ, ช่วย
- [x] `docs/demo.md` สคริปต์สาธิต 10 นาที + แผนสำรอง + Q&A
- [x] **หน้า `/enroll`** ลงทะเบียน/ทดสอบใบหน้าผ่านเบราว์เซอร์ (เว็บแคม + อัปโหลด/ถ่ายจากมือถือ)
- [x] **หน้า `/report` + `/api/report`** รายงานย้อนหลังหลายวัน พร้อมค่า "ความสม่ำเสมอ" (adherence)
- [x] **หน้า `/schedule` + `/api/schedule`** แก้ตารางยาจากเว็บ (เครื่องดึงไปใช้เองตอนบูต/ทุก 10 นาที/คำสั่ง `ตาราง`)
- [x] `/api/report.csv` ดาวน์โหลดรายงานเป็น CSV (มี BOM ให้ Excel อ่านไทยได้)
- [x] เทสต์ backend อัตโนมัติ **22 เคส** ผ่านทั้งหมด
- [ ] ตัวเลือกขั้นสูงที่ยังไม่ทำ: หน้าตั้งค่า WiFi จากเว็บ (ตอนนี้ต้องแก้ `config.h`/`secrets.h` แล้วแฟลช)

## ข้อจำกัดที่ต้องรู้

1. **ฟอนต์ไทยบน OLED** — Adafruit_SSD1306 ใช้ฟอนต์ ASCII จึงแสดงข้อความอังกฤษ/ตัวเลข
   ถ้าต้องการไทยต้องเปลี่ยนไปใช้ U8g2 + ฟอนต์ไทย (กิน flash เพิ่ม)
2. **Telegram ใช้ `setInsecure()`** เพื่อความง่ายในการทดสอบ (ไม่ตรวจ certificate)
   ถ้าใช้งานจริงควรเปลี่ยนเป็น `setTrustAnchors()` + fingerprint
3. **โหมดประหยัดพลังงาน** ทำเป็น loop 30 วินาที + WiFi modem sleep (ไม่ใช้ deep sleep)
   เพราะ deep sleep จะทำให้ปุ่ม/เสียงแจ้งเตือนหยุดทำงาน — สลับได้ที่ `DEEP_SLEEP_ENABLED` ใน config.h
4. ESP32-CAM ไม่มีพอร์ต USB ต้องแฟลชผ่าน FTDI อีกตัว (ตอนนี้ FTDI ต่อกับ ESP8266 อยู่)
5. **esp32-camera** ไม่อยู่ใน Arduino Library Manager — `arduino-cli lib install esp32-camera` จะไม่เจอ
   ต้องใช้ `scripts/install_toolchain.sh` (โคลนจาก GitHub + เติม `library.properties` ให้) หรือคัดลอกโฟลเดอร์ลง `~/Arduino/libraries` เอง
6. **ต้องเปลี่ยน Telegram bot token ใหม่** — token เดิมเคยอยู่ในไฟล์ plaintext (`config.h`/`Keyapi.txt`) และถูก commit ไว้ในประวัติ git
   ให้ revoke ที่ @BotFather แล้วออก token ใหม่ ใส่ใน `secrets.h` (ไฟล์นั้นไม่เข้า git)
7. `/dev/ttyUSB0` เขียนไม่ได้จาก 2 ชั้น:
   - บนเครื่องจริงพอร์ตเป็น `root:uucp` แต่ผู้ใช้ยังไม่อยู่ในกลุ่ม `uucp` → `sudo usermod -aG uucp $USER` แล้ว logout/login ใหม่
   - ถ้ารัน `arduino-cli` จากใน VS Code ที่เป็น Flatpak จะโดน sandbox บล็อกอุปกรณ์ (`Port monitor error: open failed: Permission denied`)
     → ให้สั่งแฟลชจาก terminal ของเครื่องจริง หรือผ่าน `flatpak-spawn --host`
     ตัวอย่าง: `flatpak-spawn --host ~/.local/bin/arduino-cli upload -p /dev/ttyUSB0 --fqbn esp8266:esp8266:nodemcuv2 --build-path build/medbox firmware/esp8266_medbox`
8. **ระบบรู้จำใบหน้าแบบ LBPH** ต้องการหน้าเต็ม หันตรง และแสงพอ (Haar cascade หา frontal face)
   แนะนำลงทะเบียน 2–3 รูปต่อคน ความแม่นยำต่ำกว่า ArcFace/FaceNet มาก
   ถ้าต้องการแม่นขึ้นให้เปลี่ยนตัวเรียกใน `runRecognizer()` (backend/server.js) เป็น ArcFace/face_recognition
   โดย API ฝั่งกล่องยาไม่ต้องแก้ (ยังตอบ `{match:true|false}` เหมือนเดิม)
9. **OpenCV เป็นของ Python ไม่ใช่ของ Node** — ต้องติดตั้งแยก
   `python3 -m pip install --user opencv-contrib-python-headless numpy`
   ถ้าเครื่องที่นำไปเดโมไม่มี ให้ใช้โหมดจำลอง `FACE_VERDICT=allow node backend/server.js` (ตอบผ่านเสมอ)
   หรือ `FACE_VERDICT=deny` (ตอบไม่ผ่านเสมอ) เพื่อซ้อมระบบโดยไม่ต้องมีใบหน้าจริง
