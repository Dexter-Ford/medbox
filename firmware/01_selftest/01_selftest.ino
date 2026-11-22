/*
 * 01_selftest.ino — ทดสอบฮาร์ดแวร์กล่องยา (ESP8266 / NodeMCU v2)
 * ---------------------------------------------------------------
 * วิธีใช้: อัปโหลดแล้วเปิด Serial Monitor ที่ 115200
 *   - ตรวจว่าอุปกรณ์ I2C (OLED / RTC) อยู่ขาคู่ไหน
 *   - ตรวจ load cell + HX711 ว่าอ่านค่าได้
 *   - ตรวจ IR sensor (มีคน = LOW) ใช้ยืนยันคนมาหน้ากล่อง
 *   - ทดสอบ buzzer / LED / ปุ่มกด
 *   - สแกน WiFi เพื่อยืนเสถียรภาพเสาอากาศ
 * ผลลัพธ์จะบอกว่าอะไรผ่าน / อะไรต้องแก้
 */
#include <ESP8266WiFi.h>
#include <Wire.h>
#include <HX711.h>
#include <RTClib.h>
#include <Adafruit_SSD1306.h>
#define HAS_HX711 1
#define HAS_RTC   1
#define HAS_OLED  1

// ===== ขาที่วัดได้จริงจาก self-test รอบแรก =====
// I2C อยู่ที่ D1=SDA(GPIO5) / D2=SCL(GPIO4) — สลับจากค่าที่ Arduino ตั้งไว้เดิม
#define PIN_I2C_SDA    D1   // GPIO5
#define PIN_I2C_SCL    D2   // GPIO4
#define PIN_HX711_DT   D5   // GPIO14 (ยืนยันจาก self-test รอบ 2: DT=D5 / SCK=D6)
#define PIN_HX711_SCK  D6   // GPIO12
#define PIN_IR_SENSOR  A0   // <- IR sensor (OUT ของโมดูล) ย้ายจาก D7 มา A0
#define IR_USE_ANALOG  1    // 1 = analogRead(A0) · 0 = digitalRead (ใช้กับ D7)
#define IR_ANALOG_THRESHOLD 512  // analogRead > 512 = HIGH (ว่าง)
#define PIN_BUZZER     D8   // GPIO15 (ย้ายจาก D7 ให้ IR)
// 0 = ดังเมื่อ HIGH (ปกติ) · 1 = โมดูล trigger ด้วย LOW (ยืนยันจากของจริงแล้ว = 1)
#define BUZZER_ACTIVE_LOW 1
#define PIN_LED        D4   // GPIO2
#define PIN_BTN_TAKEN  D0   // GPIO16 (ต้องมี R pull-up 10k ภายนอก)
#define PIN_BTN_SNOOZE D3   // GPIO0

struct I2CPair { uint8_t sda, scl; const char *label; };

// คู่ขาที่จะลองไล่หา bus จริง (เรียงตามโอกาส)
// หมายเหตุ: ไม่ลอง D8 (GPIO15 มี pull-down -> SCL ค้าง) และ D0 (GPIO16 ไม่มี pull-up)
I2CPair kPairs[] = {
  {PIN_I2C_SDA, PIN_I2C_SCL, "D1=SDA / D2=SCL (ค่าที่วัดได้)"},
  {PIN_I2C_SCL, PIN_I2C_SDA, "D2=SDA / D1=SCL (สลับ)"},
  {D6, D5,                  "D6=SDA / D5=SCL"},
  {D5, D6,                  "D5=SDA / D6=SCL"},
  {D3, D4,                  "D3=SDA / D4=SCL"},
  {D4, D3,                  "D4=SDA / D3=SCL"},
};
const int kPairCount = sizeof(kPairs) / sizeof(kPairs[0]);

uint8_t gSda = PIN_I2C_SDA;
uint8_t gScl = PIN_I2C_SCL;
uint8_t gDev[8];
int     gDevCount = 0;

bool gOledOk = false;
bool gRtcOk  = false;
bool gHxOk   = false;

#if HAS_OLED
Adafruit_SSD1306 oled(128, 64, &Wire, -1);
#endif
#if HAS_RTC
RTC_DS3231 rtc;
#endif
#if HAS_HX711
HX711 scale;
#endif

void sep() { Serial.println(F("--------------------------------------------------")); }

const char *i2cName(uint8_t a) {
  switch (a) {
    case 0x3C: case 0x3D: return "OLED SSD1306";
    case 0x27: case 0x3F: return "LCD 16x2 (PCF8574)";
    case 0x57: return "EEPROM AT24C32 (บอร์ด DS3231)";
    case 0x68: return "RTC DS3231/DS1307";
    case 0x76: case 0x77: return "BME280/BMP280";
    default:   return "ไม่รู้จัก";
  }
}

int scanI2C(uint8_t sda, uint8_t scl, uint8_t *out, int maxOut, bool verbose) {
  Wire.begin(sda, scl);
  Wire.setClock(100000);
  int n = 0;
  for (uint8_t a = 1; a < 127; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) {
      if (verbose) Serial.printf("       ..พบ 0x%02X (%s)\n", a, i2cName(a));
      if (n < maxOut) out[n++] = a;
    }
    yield();
  }
  // ESP8266 core ไม่มี Wire.end() — เรียก begin(sda,scl) ซ้ำเพื่อเปลี่ยนขาได้เลย
  return n;
}

void testI2C() {
  sep();
  Serial.println(F("[1/6] หา I2C bus (OLED / RTC)"));
  int best = 0, bestIdx = 0;
  for (int i = 0; i < kPairCount; i++) {
    uint8_t tmp[8];
    int n = scanI2C(kPairs[i].sda, kPairs[i].scl, tmp, 8, false);
    Serial.printf("  %-32s -> พบ %d อุปกรณ์\n", kPairs[i].label, n);
    if (n > best) { best = n; bestIdx = i; }
  }
  if (best == 0) {
    Serial.println(F("  [FAIL] ไม่พบอุปกรณ์ I2C เลย"));
    Serial.println(F("         ตรวจ: VCC=3.3V, GND ร่วม, SDA/SCL ไม่สลับ, สายไม่หลุด"));
    return;
  }
  gSda = kPairs[bestIdx].sda;
  gScl = kPairs[bestIdx].scl;
  Serial.printf("  [OK] ใช้คู่ขา: %s\n", kPairs[bestIdx].label);
  gDevCount = scanI2C(gSda, gScl, gDev, 8, true);
  Wire.begin(gSda, gScl);
  Wire.pins(gSda, gScl);   // ให้ Wire.begin() ที่ library เรียกเองใช้ขาเดียวกัน
  Serial.printf("  สรุป: พบ %d อุปกรณ์บน SDA=GPIO%u SCL=GPIO%u\n", gDevCount, gSda, gScl);
}

void testRtcAndOled() {
  sep();
  Serial.println(F("[2/7] ทดสอบ RTC + OLED บน bus ที่พบ"));

  for (int i = 0; i < gDevCount; i++) if (gDev[i] == 0x68) {
#if HAS_RTC
    if (rtc.begin(&Wire)) {
      if (rtc.lostPower()) {
        Serial.println(F("  [WARN] RTC ไม่มีไฟสำรอง (ถ่าน CR2032 หมด) - ต้อง sync เวลาใหม่"));
      }
      DateTime now = rtc.now();
      Serial.printf("  [OK] RTC: %04d-%02d-%02d %02d:%02d:%02d\n",
                    now.year(), now.month(), now.day(),
                    now.hour(), now.minute(), now.second());
      gRtcOk = true;
    } else {
      Serial.println(F("  [FAIL] rtc.begin() ไม่ผ่าน"));
    }
#endif
  }

  for (int i = 0; i < gDevCount; i++) if (gDev[i] == 0x3C || gDev[i] == 0x3D) {
#if HAS_OLED
    // periphBegin=false: ห้ามให้ library เรียก Wire.begin() ทับขาที่สแกนเจอ
    bool ok = oled.begin(SSD1306_SWITCHCAPVCC, gDev[i], false, false);
    oled.clearDisplay();
    oled.setTextColor(SSD1306_WHITE);
    oled.setTextSize(1);
    oled.setCursor(0, 0);  oled.println(F("MedBox self-test"));
    oled.setCursor(0, 16); oled.println(F("I2C bus OK"));
    oled.setCursor(0, 32); oled.printf("SDA=%u SCL=%u\n", gSda, gScl);
    oled.setCursor(0, 48); oled.println(F("ESP8266 + OLED"));
    oled.display();
    if (ok) {
      gOledOk = true;
      Serial.printf("  [OK] OLED ที่ 0x%02X (ดูหน้าจอว่าแสดงข้อความไหม)\n", gDev[i]);
    } else {
      Serial.printf("  [FAIL] OLED ที่ 0x%02X ไม่ตอบหลัง init\n", gDev[i]);
    }
#endif
  }
  if (!gRtcOk) Serial.println(F("  [--] ไม่พบ RTC (ถ้ามี ตรวจ 0x68 / ถ่าน / สาย)"));
  if (!gOledOk) Serial.println(F("  [--] ไม่พบ OLED (ตรวจ 0x3C / 7 ขา=SPI จะไม่เจอใน I2C scan)"));
}

// คู่ขาที่จะลองหาสำหรับ HX711 (ไล่ทีละคู่จนกว่าจะอ่านค่าได้)
struct HxPair { uint8_t dt; uint8_t sck; const char *label; };
HxPair kHxPairs[] = {
  {PIN_HX711_DT,  PIN_HX711_SCK, "DT=D5 / SCK=D6 (ค่าจริง)"},
  {PIN_HX711_SCK, PIN_HX711_DT,  "DT=D6 / SCK=D5 (สลับ)"},
  {D6, D4,                       "DT=D6 / SCK=D4"},
  {D4, D6,                       "DT=D4 / SCK=D6"},
};

bool hxTryPair(uint8_t dt, uint8_t sck, uint32_t waitMs) {
  scale.begin(dt, sck);
  uint32_t t0 = millis();
  while (!scale.is_ready() && millis() - t0 < waitMs) { delay(5); yield(); }
  return scale.is_ready();
}

void testHX711() {
  sep();
  Serial.println(F("[3/7] ทดสอบ load cell + HX711"));
#if HAS_HX711
  int found = -1;
  for (size_t i = 0; i < sizeof(kHxPairs) / sizeof(kHxPairs[0]); i++) {
    bool ok = hxTryPair(kHxPairs[i].dt, kHxPairs[i].sck, 900);
    Serial.printf("  %-24s -> %s\n", kHxPairs[i].label, ok ? "พร้อม" : "ไม่ตอบ");
    if (ok) { found = (int)i; break; }
  }

  if (found < 0) {
    Serial.println(F("  [FAIL] ไม่พบสัญญาณ HX711"));
    Serial.println(F("         ตรวจ: VCC(3.3V), GND ร่วม, DT(DOUT)->D5, SCK->D6"));
    Serial.println(F("         HX711 บอร์ดเขียวใช้ 3.3V ได้ / บอร์ดแดงมักต้อง 5V + level shifter"));
    Serial.println(F("         ถ้าสาย DT/SCK สลับกัน ให้แก้ PIN_HX711_DT/SCK ใน config.h"));
    return;
  }

  uint8_t dt = kHxPairs[found].dt, sck = kHxPairs[found].sck;
  Serial.printf("  [OK] ใช้คู่ขา: %s (DT=GPIO%u SCK=GPIO%u)\n", kHxPairs[found].label, dt, sck);

  long mn = 2147483647L, mx = -2147483648L;
  int got = 0;
  for (int i = 0; i < 8; i++) {
    uint32_t t0 = millis();
    while (!scale.is_ready() && millis() - t0 < 800) delay(5);
    if (!scale.is_ready()) { Serial.println(F("  ... อ่านไม่ทัน (timeout)")); continue; }
    long v = scale.read();
    Serial.printf("  raw[%d] = %ld\n", i, v);
    if (v < mn) mn = v;
    if (v > mx) mx = v;
    got++;
    delay(200);
  }
  if (got == 0) {
    Serial.println(F("  [FAIL] อ่านค่าไม่ได้"));
  } else if (mn == mx && (mn == 0 || mn == 8388607L)) {
    Serial.println(F("  [FAIL] ค่าไม่เปลี่ยน (อิ่มตัว): load cell ยังไม่ต่อ หรือ E+/E-/A+/A- สลับ"));
  } else if (mn == mx) {
    Serial.println(F("  [WARN] ค่าคงที่: ลองเอานิ้วกด/วางของดูว่าเลขเปลี่ยนไหม"));
  } else {
    Serial.printf("  [OK] ช่วงค่า %ld..%ld (ต่างกัน %ld) - ใช้คาลิเบรตต่อได้\n", mn, mx, mx - mn);
    gHxOk = true;
  }
#else
  Serial.println(F("  [SKIP] ไม่ได้ติดตั้ง library HX711"));
#endif
}

bool gIrOk = false;

// อ่านขา IR: analogRead เมื่อ IR_USE_ANALOG = 1 (A0) · digitalRead เมื่อใช้ D7
int irReadRaw() {
#if IR_USE_ANALOG
  return (analogRead(PIN_IR_SENSOR) > IR_ANALOG_THRESHOLD) ? HIGH : LOW;
#else
  return digitalRead(PIN_IR_SENSOR);
#endif
}

void testIR() {
  sep();
  Serial.println(F("[4/7] ทดสอบ IR sensor (10 วินาที)"));
  Serial.println(F("      >>> เอามือโบกหน้าเซนเซอร์ 2-3 ครั้ง"));
#if IR_USE_ANALOG
  int idleAnalog = analogRead(PIN_IR_SENSOR);
  int idle = irReadRaw();
  Serial.printf("  ขาที่ใช้ = A0 (analog) | ค่าดิบ A0=%d -> OUT=%d (%s)\n", idleAnalog, idle,
                idle == LOW ? "LOW = กำลังตรวจพบ" : "HIGH = ว่าง");
#else
  pinMode(PIN_IR_SENSOR, INPUT_PULLUP);  // pull-up ภายในกันขาลอย (ถ้าไม่ได้ต่อโมดูลจะอ่าน HIGH = ว่าง)
  int idle = irReadRaw();
  Serial.printf("  ขาที่ใช้ = D7 (digital) | ค่าตอนเริ่ม = %d (%s)\n", idle,
                idle == LOW ? "LOW = กำลังตรวจพบสิ่งกีดขวาง" : "HIGH = ว่าง");
#endif

  bool seen = false;
  int last = idle;
  uint32_t t0 = millis();
  while (millis() - t0 < 10000) {
    int v = irReadRaw();
    if (v != last) {
      Serial.printf("  IR -> %s (t=%.1f s)\n",
                    v == LOW ? "LOW (ตรวจพบ)" : "HIGH (ว่าง)", (millis() - t0) / 1000.0);
      if (v == LOW) { seen = true; beep(1800, 40); }
      last = v;
    }
    delay(10);
  }
  gIrOk = seen;
  if (gIrOk) {
    Serial.println(F("  [OK] IR sensor ตอบสนอง -> ใช้ยืนยันคนมาแล้วปิดเสียงได้"));
  } else if (idle == LOW) {
    Serial.println(F("  [WARN] OUT ค้างที่ LOW ตลอด -> โมดูลอาจไม่มีไฟเลี้ยง หรือขั้วกลับ"));
    Serial.println(F("         (ถ้าไม่มีคนแล้วยัง LOW = ปรับ trimpot หรือเซนเซอร์เสีย)"));
    Serial.println(F("         หมายเหตุ: A0 ไม่มี pull-up ภายใน ถ้า OUT ไม่ได้ต่อ = อ่าน LOW"));
  } else {
    Serial.println(F("  [FAIL] ไม่เห็นการเปลี่ยนแปลงของสัญญาณ"));
    Serial.println(F("         ตรวจ: VCC=3.3V/5V ตามโมดูล, GND ร่วม, OUT->A0"));
    Serial.println(F("         หมุน trimpot บนโมดูลให้ LED ติดตอนเอามือบัง (ระยะ ~2-15 ซม.)"));
    Serial.println(F("         ถ้าโมดูลของคุณกลับขั้ว (ว่าง=LOW) ให้ตั้ง IR_ACTIVE_LOW false ใน config.h"));
  }
}

void buzzerIdle() {
  // ★ ขับระดับให้ชัดทั้ง 2 กรณี (เดิม active-HIGH เรียกแค่ noTone() -> ถ้าขาค้าง HIGH จะดังยาว)
  noTone(PIN_BUZZER);                    // noTone() = digitalWrite(pin, LOW)
  pinMode(PIN_BUZZER, OUTPUT);
#if BUZZER_ACTIVE_LOW
  digitalWrite(PIN_BUZZER, HIGH);        // โมดูล trigger ด้วย LOW -> HIGH = เงียบ
#else
  digitalWrite(PIN_BUZZER, LOW);         // active-HIGH -> LOW = เงียบ
#endif
}

void beep(uint16_t freq, uint16_t ms) {
#if BUZZER_ACTIVE_LOW
  (void)freq;                            // active-LOW: เสียงมาจากออสซิลเลเตอร์ในโมดูล
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, LOW);         // LOW = ดัง
#else
  pinMode(PIN_BUZZER, OUTPUT);
  tone(PIN_BUZZER, freq);
#endif
  digitalWrite(PIN_LED, HIGH);
  delay(ms);
  buzzerIdle();
  digitalWrite(PIN_LED, LOW);
  delay(120);
}

void testAudioVisualButtons() {
  sep();
  Serial.println(F("[5/7] ทดสอบ Buzzer / LED / ปุ่ม (10 วินาที)"));
  Serial.println(F("      >>> ให้กดปุ่มทั้ง 2 ตัวสลับกันเพื่อดูว่าตรวจพบไหม"));
  pinMode(PIN_BUZZER, OUTPUT);
  pinMode(PIN_LED, OUTPUT);
  pinMode(PIN_BTN_TAKEN, INPUT_PULLUP);
  pinMode(PIN_BTN_SNOOZE, INPUT_PULLUP);

  int b1 = digitalRead(PIN_BTN_TAKEN);
  int b2 = digitalRead(PIN_BTN_SNOOZE);
  if (b1 == LOW) Serial.println(F("  [WARN] ปุ่มรับยา (D0) อ่านได้ LOW ตลอด -> ขาด R pull-up 10k"));
  if (b2 == LOW) Serial.println(F("  [WARN] ปุ่ม Snooze (D3) อ่านได้ LOW ตลอด -> ปุ่มค้าง/ต่อ GND"));

  bool seen1 = false, seen2 = false;
  for (int i = 0; i < 3; i++) beep(2000, 180);   // ต้องได้ยินเสียง + LED ติด

  uint32_t t0 = millis();
  int last1 = b1, last2 = b2;
  while (millis() - t0 < 10000) {
    int v1 = digitalRead(PIN_BTN_TAKEN);
    int v2 = digitalRead(PIN_BTN_SNOOZE);
    if (v1 != last1) {
      Serial.printf("  ปุ่มรับยา (D0) -> %s\n", v1 == LOW ? "กด" : "ปล่อย");
      if (v1 == LOW) { seen1 = true; beep(2500, 60); }
      last1 = v1;
    }
    if (v2 != last2) {
      Serial.printf("  ปุ่ม Snooze (D3) -> %s\n", v2 == LOW ? "กด" : "ปล่อย");
      if (v2 == LOW) { seen2 = true; beep(1500, 60); }
      last2 = v2;
    }
    delay(15);
  }
  buzzerIdle();
  digitalWrite(PIN_LED, LOW);
  Serial.printf("  ปุ่มรับยา: %s | ปุ่ม Snooze: %s\n",
                seen1 ? "ตรวจพบ [OK]" : "ไม่พบ [--]",
                seen2 ? "ตรวจพบ [OK]" : "ไม่พบ [--]");
  Serial.println(F("  (ถ้าไม่ได้ยินเสียง buzzer: ลองต่อผ่าน TR S8050 + R1k, Buzzer แบบ active ใช้ DC ก็ดัง)"));
}

void testWifi() {
  sep();
  Serial.println(F("[6/7] สแกน WiFi"));
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  int n = WiFi.scanNetworks();
  Serial.printf("  พบสัญญาณ %d เครือข่าย\n", n);
  for (int i = 0; i < n && i < 5; i++)
    Serial.printf("   %2d dBm  %s\n", WiFi.RSSI(i), WiFi.SSID(i).c_str());
  if (n == 0) Serial.println(F("  [WARN] ไม่เจอเลย -> เสาอากาศ/บอร์ดมีปัญหา"));
  else Serial.println(F("  [OK] WiFi ทำงาน"));
}

void testAnalog() {
  sep();
  Serial.println(F("[7/7] ตรวจ ADC (A0) สำหรับวัดแบตเตอรี่"));
  int raw = analogRead(A0);
  Serial.printf("  A0 = %d (%.2f V ที่ขา A0)\n", raw, raw * 3.3f / 1023.0f);
  if (raw < 20 || raw > 1010)
    Serial.println(F("  [WARN] ค่าติดขอบ -> A0 ลอยอยู่ (ยังไม่ได้ต่อ divider) ไม่เป็นไรถ้าไม่ใช้ฟังก์ชันแบต"));
  else
    Serial.println(F("  [OK] มีแรงดันที่ A0 (ตรวจสัดส่วน divider ก่อนใช้จริง)"));
}

void setup() {
  Serial.begin(115200);
  delay(400);
  sep();
  Serial.println(F("  MedBox hardware self-test"));
  Serial.printf("  Chip   : %08X  Flash: %u KB  Free heap: %u B\n",
                ESP.getChipId(), ESP.getFlashChipRealSize() / 1024, ESP.getFreeHeap());
  Serial.println(F("  FQBN   : esp8266:esp8266:nodemcuv2"));
  sep();

  testI2C();
  testRtcAndOled();
  testHX711();
  testIR();
  testAudioVisualButtons();
  testWifi();
  testAnalog();

  sep();
  Serial.println(F("  สรุปผลรวม"));
  Serial.printf("   I2C  : %s\n", gDevCount ? "OK" : "FAIL");
  Serial.printf("   OLED : %s\n", gOledOk ? "OK" : "-");
  Serial.printf("   RTC  : %s\n", gRtcOk ? "OK" : "-");
  Serial.printf("   HX711: %s\n", gHxOk ? "OK" : "-");
  Serial.printf("   IR   : %s\n", gIrOk ? "OK" : "-");
  Serial.println(F("  ----------------------------"));
  Serial.println(F("  ถ้าขา I2C ไม่ตรงกับ config.h ให้แก้ PIN_I2C_SDA/PIN_I2C_SCL"));
  Serial.println(F("  ดูค่าที่พิมพ์ไว้ด้านบน แล้วอัปเดต firmware/esp8266_medbox/config.h"));
  sep();
}

void loop() {
  static uint32_t last = 0;
  if (millis() - last < 3000) return;
  last = millis();
  Serial.printf("[alive] heap=%u B  btn_taken=%d  btn_snooze=%d  IR=%d  A0=%d\n",
                ESP.getFreeHeap(), digitalRead(PIN_BTN_TAKEN), digitalRead(PIN_BTN_SNOOZE),
                irReadRaw(), analogRead(A0));
}
