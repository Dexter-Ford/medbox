/*
 * 03_ir_test.ino — ทดสอบ/ปรับ IR sensor ให้ "ผ่าน" (ESP8266 / NodeMCU v2)
 * ---------------------------------------------------------------------------
 * ใช้เมื่อ `01_selftest` ข้อ [4/7] ยังไม่ผ่าน (เช่น OUT ค้าง LOW) หรือต้องหมุน
 * trimpot ให้แม่น — สเก็ตช์นี้จะพิมพ์ค่าขา A0 (analog) หรือ D7 (digital) ต่อเนื่อง
 * พร้อมสรุปผลให้อ่านง่าย
 *
 * การต่อ (3 เส้น):   VCC -> 3V3 | GND -> G | OUT -> A0   (ค่าเริ่มต้น)
 *   เปลี่ยนขา: แก้ PIN_IR_SENSOR + IR_USE_ANALOG ด้านล่าง (D7 = 0, A0 = 1)
 *   ถ้าเลี้ยง 3.3V แล้ว OUT ค้าง LOW ให้เลี้ยง 5V จาก VIN แล้วลดแรงดันที่ OUT:
 *
 *        OUT --[1k]--+-- A0
 *                    |
 *                  [2k]
 *                    |
 *                   GND          5V x 2k/(1k+2k) = 3.3V (ปลอดภัยกับ GPIO)
 *
 * วิธีใช้: อัปโหลด -> เปิด Serial Monitor 115200
 *   เอามือบังหน้าเซนเซอร์ 3-5 ซม. แล้วปล่อย สลับกัน 2-3 ครั้ง
 *   (ต้องบัง "ด้านหน้า" โมดูล ตรงแนว LED คู่ ไม่ใช่ด้านข้าง/ด้านหลัง)
 *
 * คำสั่ง (พิมพ์ 1 ตัวอักษร ไม่ต้องกด Enter):
 *   p = หยุด/เริ่ม พิมพ์บรรทัดสถานะ 0.5 วิ   r = รีเซ็ตตัวนับ
 *   b = เปิด/ปิด beep                     i = สลับขั้ว active LOW/HIGH
 *   s = สรุปผล                             h = เมนู
 *
 * เกณฑ์ผ่าน: ต้องเห็น OUT เปลี่ยน HIGH -> LOW -> HIGH อย่างน้อย 1 ครั้ง
 *   (ตอนตรวจพบ OUT=0 และ LED D4 ติด — ถ้ายังไม่ต่อ buzzer/ LED ก็ไม่ถือว่าไม่ผ่าน
 *    ให้ดู log เป็นหลัก)
 *
 * ขา: D7=IR (GPIO13), D8=buzzer (GPIO15, ไม่บังคับ), D4=LED (GPIO2, ไม่บังคับ)
 */
#include <Arduino.h>

#define PIN_IR_SENSOR  A0   // ขา OUT ของโมดูล IR — ย้ายจาก D7 มา A0 (ดู IR_USE_ANALOG)
                            //   กลับไป D7: ตั้ง PIN_IR_SENSOR D7 + IR_USE_ANALOG 0
#define IR_USE_ANALOG  1    // 1 = analogRead(A0) > threshold = HIGH · 0 = digitalRead(D7)
#define IR_ANALOG_THRESHOLD 512
#define PIN_BUZZER     D8   // GPIO15 — beep ตอนตรวจพบ (ไม่ต่อก็ได้)
// ★ ยืนยันจากของจริง: โมดูล buzzer ของกล่องนี้ trigger ด้วย LOW (active-LOW)
//   ถ้าตั้ง 0 จะได้ยิน "เสียงยาวต่อเนื่อง" ตอนสั่งเงียบ (noTone -> ขา LOW = ดัง)
#define BUZZER_ACTIVE_LOW 1
#define PIN_LED        D4   // GPIO2  — ติดตอนตรวจพบ (ไม่ต่อก็ได้)

// ให้ตรงกับ firmware/esp8266_medbox/config.h
bool     irActiveLow = true;     // true = ไม่มีคน HIGH / มีคน LOW (โมดูล FC-51)
uint32_t kConfirmMs  = 120;      // debounce เท่ากับ IR_CONFIRM_MS

bool beepOn  = true;             // ปิดได้ด้วยคำสั่ง b
bool printOn = true;             // หยุดบรรทัดสถานะได้ด้วยคำสั่ง p

int      raw = -1;               // ค่าที่อ่านได้ล่าสุด (HIGH/LOW)
int      rawAnalog = 0;          // ค่าดิบจาก analogRead (ใช้เมื่อ IR_USE_ANALOG = 1)
int      a0Min = 4095;           // ค่า A0 ต่ำสุดที่เคยเห็น (ดูว่าสัญญาณขยับจริงไหม)
int      a0Max = 0;              // ค่า A0 สูงสุดที่เคยเห็น
int      rawLast = -1;           // ค่าก่อนหน้า (ใช้จับการเปลี่ยน)
uint32_t lastChangeMs = 0;       // เวลาที่ค่าดิบเริ่มเปลี่ยน (ใช้ debounce)
uint32_t lastPrintMs  = 0;
uint32_t lastTickMs   = 0;
uint32_t bootMs       = 0;

bool     present = false;        // สถานะที่ผ่าน debounce = "มีคน"
bool     everLow  = false;       // เคยเห็น OUT = LOW หรือยัง
bool     everHigh = false;       // เคยเห็น OUT = HIGH หรือยัง
uint32_t nDetect = 0;            // จำนวนครั้งที่ตรวจพบ
uint32_t nRelease = 0;           // จำนวนครั้งที่ปล่อย
float    lowMs = 0, highMs = 0;  // เวลารวมของแต่ละระดับ

// อ่านขา IR: analogRead เมื่อ IR_USE_ANALOG = 1 (A0) · digitalRead เมื่อใช้ D7
int readIr() {
#if IR_USE_ANALOG
  rawAnalog = analogRead(PIN_IR_SENSOR);
  if (rawAnalog < a0Min) a0Min = rawAnalog;
  if (rawAnalog > a0Max) a0Max = rawAnalog;
  return (rawAnalog > IR_ANALOG_THRESHOLD) ? HIGH : LOW;
#else
  rawAnalog = 0;
  return digitalRead(PIN_IR_SENSOR);
#endif
}

void menu() {
  Serial.println(F("--- คำสั่ง: p=หยุดพิมพ์ r=รีเซ็ต b=beep i=สลับขั้ว s=สรุป h=เมนู ---"));
}

void buzzerIdle() {
  // ★ ต้อง "ขับระดับ" ให้ชัดทั้ง 2 กรณี — เดิมกรณี active-HIGH เรียกแค่ noTone()
  //   ถ้าขาลอย/ค้าง HIGH อยู่ โมดูลจะดังยาวตลอดและหาทางดับไม่ได้
  noTone(PIN_BUZZER);                    // noTone() = digitalWrite(pin, LOW)
  pinMode(PIN_BUZZER, OUTPUT);
#if BUZZER_ACTIVE_LOW
  digitalWrite(PIN_BUZZER, HIGH);        // โมดูล trigger ด้วย LOW -> HIGH = เงียบ
#else
  digitalWrite(PIN_BUZZER, LOW);         // active-HIGH -> LOW = เงียบ
#endif
}

void beep(uint16_t freq, uint16_t ms) {
  if (!beepOn) return;
#if BUZZER_ACTIVE_LOW
  (void)freq;                            // โมดูล active-LOW: เสียงมาจากออสซิลเลเตอร์ในโมดูล
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, LOW);         // LOW = ดัง
  delay(ms);
#else
  pinMode(PIN_BUZZER, OUTPUT);
  tone(PIN_BUZZER, freq);
  delay(ms);
#endif
  buzzerIdle();
}

void printStatus() {
  float t = (millis() - bootMs) / 1000.0f;
  float total = lowMs + highMs;
  if (total <= 0) total = 0.001f;
#if IR_USE_ANALOG
  char col[40];
  snprintf(col, sizeof(col), "A0=%4d mn=%4d mx=%4d ", rawAnalog,
           a0Min == 4095 ? rawAnalog : a0Min, a0Max == 0 ? rawAnalog : a0Max);
#else
  const char *col = "";
#endif
  Serial.printf("[%7.2fs] %sOUT=%d %-4s state=%-5s detect=%lu low=%4.1fs (%2.0f%%)\n",
                t, col, raw, raw ? "HIGH" : "LOW",
                present ? "มีคน" : "ว่าง",
                (unsigned long)nDetect, lowMs, 100.0f * lowMs / total);
}

void printSummary() {
  float t = (millis() - bootMs) / 1000.0f;
  bool pass = (nDetect >= 1) && everLow && everHigh;
  Serial.println(F("---------------- สรุป ----------------"));
  Serial.printf(" เวลาทดสอบ %.1f วิ | OUT=LOW %.1f วิ | OUT=HIGH %.1f วิ\n", t, lowMs, highMs);
  Serial.printf(" ตรวจพบ %lu ครั้ง | ปล่อย %lu ครั้ง | เคยเห็น LOW=%d HIGH=%d\n",
                (unsigned long)nDetect, (unsigned long)nRelease, everLow, everHigh);
#if IR_USE_ANALOG
  Serial.printf(" ค่า A0: ต่ำสุด=%d สูงสุด=%d %s\n", a0Min, a0Max,
                (a0Max - a0Min < 50) ? "(นิ่งเกือบสนิท = ไม่มีสัญญาณเข้าขา/OUT ค้าง)" : "(ขยับได้ = มีสัญญาณ)");
#endif
  if (pass) {
    Serial.println(F(" ผล: ผ่าน [OK] — เซนเซอร์ตอบสนอง ใช้ปิดเสียงเตือนได้"));
    Serial.println(F("      ขั้นต่อไป: แฟลช esp8266_medbox -> สั่ง \"ทดสอบ\" ใน Telegram"));
  } else if (everLow && !everHigh) {
    Serial.println(F(" ผล: ไม่ผ่าน [WARN] OUT ค้าง LOW ตลอด"));
    Serial.println(F("      -> ไฟเลี้ยงไม่พอ (ลองเลี้ยง 5V) หรือ trimpot หมุนผิดทาง"));
    Serial.println(F("      -> ตรวจสาย OUT ว่าช็อตลง GND / ลองถอด OUT ออกจากขา IR แล้วดูว่าเปลี่ยนเป็น HIGH ไหม"));
#if IR_USE_ANALOG
    Serial.println(F("      -> ดูค่า A0= ด้วย: ~0 = ไม่มีสัญญาณเข้าขาเลย (OUT ไม่ได้ต่อ/ไม่ได้ขับ HIGH)"));
#endif
  } else if (everHigh && !everLow) {
    Serial.println(F(" ผล: ไม่ผ่าน [FAIL] ไม่เห็นการเปลี่ยนระดับเลย"));
    Serial.println(F("      -> OUT ต่อผิดขา / บังไม่ตรงด้านหน้า / trimpot ไกลเกิน"));
    Serial.println(F("      -> ถ้าโมดูลกลับขั้ว (ว่าง=LOW) ให้กด i หรือตั้ง IR_ACTIVE_LOW false"));
  } else {
    Serial.println(F(" ผล: ยังไม่มีข้อมูลพอ — เอามือบังหน้าเซนเซอร์ 3-5 ซม. แล้วปล่อย 2-3 ครั้ง"));
  }
  Serial.println(F("-------------------------------------"));
}

void handleSerial() {
  while (Serial.available()) {
    char c = Serial.read();
    switch (c) {
      case 'p': case 'P':
        printOn = !printOn;
        Serial.printf("พิมพ์บรรทัดสถานะ: %s\n", printOn ? "เปิด" : "ปิด");
        menu();
        break;
      case 'r': case 'R':
        nDetect = nRelease = 0;
        lowMs = highMs = 0.0f;
        everLow = everHigh = false;
        a0Min = 4095; a0Max = 0;
        Serial.println("รีเซ็ตตัวนับแล้ว — เริ่มโบกมือใหม่");
        break;
      case 'b': case 'B':
        beepOn = !beepOn;
        Serial.printf("beep: %s\n", beepOn ? "เปิด" : "ปิด");
        break;
      case 'i': case 'I':
        irActiveLow = !irActiveLow;
        present = (raw == (irActiveLow ? LOW : HIGH));
        Serial.printf("สลับขั้ว -> %s\n",
                      irActiveLow ? "active LOW (ไม่มีคน=HIGH)" : "active HIGH (ไม่มีคน=LOW)");
        break;
      case 's': case 'S': printSummary(); break;
      case 'h': case 'H': case '?': menu(); break;
      default: break;   // ข้าม \r \n และตัวอักษรอื่น
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(400);

  buzzerIdle();                      // เงียบก่อน (ถ้า BUZZER_ACTIVE_LOW=1 จะขับ HIGH)
  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, LOW);
#if !IR_USE_ANALOG
  pinMode(PIN_IR_SENSOR, INPUT_PULLUP);
#endif

  bootMs = millis();
  raw = rawLast = readIr();
  lastChangeMs = lastTickMs = lastPrintMs = millis();
  present = (raw == (irActiveLow ? LOW : HIGH));

  Serial.println();
#if IR_USE_ANALOG
  Serial.println(F("=== MedBox: IR sensor test (A0 / analog) ==="));
  Serial.println(F("  ต่อ: VCC->3V3 (หรือ VIN 5V)  GND->G  OUT->A0"));
  Serial.println(F("  ไม่มี pull-up ภายใน A0 -> ถ้า OUT ลอย ค่าจะอ่านได้ราว 0 = LOW"));
#else
  Serial.println(F("=== MedBox: IR sensor test (D7 / GPIO13) ==="));
  Serial.println(F("  ต่อ: VCC->3V3 (หรือ 5V+VIN พร้อม divider 1k/2k)  GND->G  OUT->D7"));
#endif
  Serial.printf("  logic: %s | debounce %lu ms\n",
                irActiveLow ? "active LOW (ไม่มีคน=HIGH)" : "active HIGH (ไม่มีคน=LOW)",
                (unsigned long)kConfirmMs);
  Serial.printf("  ค่าตอนบูต OUT=%d (A0=%d) -> %s\n", raw, rawAnalog,
                present ? "อ่านว่า \"มีคน\"" : "อ่านว่า \"ว่าง\" (ปกติ)");
  if (present) {
    Serial.println(F("  !! ถ้าไม่มีอะไรอยู่หน้าเซนเซอร์ = ผิดปกติ ให้ตรวจ:"));
    Serial.println(F("     ไฟเลี้ยงไม่พอ (3.3V -> ลอง 5V) / trimpot / สาย OUT ช็อต GND"));
    Serial.println(F("     ถอดสาย OUT ออกจากขา IR แล้วยังขึ้น OUT=0 -> ปัญหาที่ขา/สาย ไม่ใช่เซนเซอร์"));
  }
  Serial.println(F("  >>> เอามือบังหน้าเซนเซอร์ 3-5 ซม. แล้วปล่อย สลับกัน 2-3 ครั้ง"));
  menu();
  Serial.println();
}

void loop() {
  uint32_t now = millis();
  raw = readIr();

  // สะสมเวลาตามระดับดิบ (เอาไว้ดู % เวลาที่ตรวจพบ + ตรวจว่าเคยเห็นครบทั้ง 2 ระดับ)
  float dt = (now - lastTickMs) / 1000.0f;
  lastTickMs = now;
  if (raw == LOW) { lowMs += dt; everLow = true; }
  else            { highMs += dt; everHigh = true; }

  if (raw != rawLast) {
    rawLast = raw;
    lastChangeMs = now;            // เริ่มนับ debounce ใหม่
  } else if (now - lastChangeMs >= kConfirmMs) {
    bool nowPresent = (raw == (irActiveLow ? LOW : HIGH));
    if (nowPresent != present) {
      present = nowPresent;
      if (present) {
        nDetect++;
        digitalWrite(PIN_LED, HIGH);
        Serial.printf("[%7.2fs] >>> ตรวจพบ (OUT=%d) ครั้งที่ %lu\n",
                      (now - bootMs) / 1000.0f, raw, (unsigned long)nDetect);
        beep(1800, 60);
      } else {
        nRelease++;
        digitalWrite(PIN_LED, LOW);
        Serial.printf("[%7.2fs] <<< ปล่อยแล้ว (OUT=%d) — ถอยมือออก\n",
                      (now - bootMs) / 1000.0f, raw);
        beep(1200, 40);
      }
    }
  }

  if (printOn && now - lastPrintMs >= 500) {
    lastPrintMs = now;
    printStatus();
  }

  handleSerial();
  delay(20);
}
