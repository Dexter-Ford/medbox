/*
 * MedBox 04_buzzer_test — หา "ขั้ว" ของบัซเซอร์ที่ขา D8 (GPIO15) + สั่งเงียบได้ทันที
 *
 * ใช้เมื่อ: "เสียงดังไม่หยุด" หรือ "ไม่ดังเลย" แล้วไม่รู้ว่าโมดูล trigger ด้วย HIGH หรือ LOW
 *
 *   บอร์ด: NodeMCU v2 (ESP8266)   Baud: 115200
 *   ต่อ:   โมดูล passive/active 5V -> VCC=VIN(5V)  GND=G  I-O=D8
 *
 * ค่าเริ่มต้นของสเก็ตช์นี้: บูตมาแล้ว "เงียบ" (D8 = HIGH)
 *   - ถ้าเสียงหยุดทันทีที่แฟลชสเก็ตช์นี้  = โมดูลเป็น active-LOW  -> ตั้ง BUZZER_ACTIVE_LOW 1 ใน config.h
 *   - ถ้ายิ่งดัง                              = โมดูลเป็น active-HIGH -> พิมพ์ 1 (D8=LOW = เงียบ)
 *
 * คำสั่ง (พิมพ์ 1 ตัวอักษร ไม่ต้อง Enter):
 *   0 = D8 HIGH (เงียบ?)      1 = D8 LOW (เงียบ?)
 *   t = tone ที่ D8            a = สลับ HIGH/LOW ทุก 2 วิ (ดูว่าตอนไหนเงียบ)
 *   f = เปลี่ยนความถี่ 2300/2700/4000 Hz    s = สถานะ    h = เมนู
 */
#define PIN_BUZZER  D8      // GPIO15 (มี pull-down บนบอร์ด -> บูตแล้ว LOW)
#define PIN_LED     D4      // GPIO2

#define ALT_MS      2000    // โหมดสลับ HIGH/LOW
#define STATUS_MS   2000

enum Mode : uint8_t { M_SILENT_HIGH, M_SILENT_LOW, M_TONE, M_ALT };

Mode     mode = M_SILENT_HIGH;      // บูตมาเงียบก่อน (ปลอดภัยกับโมดูล active-LOW)
uint16_t freq = 2300;
uint32_t bootMs = 0;
uint32_t altMs = 0;
uint32_t lastStatusMs = 0;
bool     altHigh = true;

const uint16_t kFreqs[] = { 2300, 2700, 4000 };

const char *modeName(Mode m) {
  switch (m) {
    case M_SILENT_HIGH: return "เงียบ (D8=HIGH)";
    case M_SILENT_LOW:  return "เงียบ (D8=LOW)";
    case M_TONE:        return "tone";
    default:            return "สลับ HIGH/LOW";
  }
}

void driveSilent() {
  noTone(PIN_BUZZER);
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, (mode == M_SILENT_HIGH) ? HIGH : LOW);
}

void driveTone() {
  pinMode(PIN_BUZZER, OUTPUT);
  tone(PIN_BUZZER, freq);
}

void applyMode() {
  digitalWrite(PIN_LED, (mode == M_TONE || mode == M_ALT) ? HIGH : LOW);

  switch (mode) {
    case M_SILENT_HIGH:
    case M_SILENT_LOW:
      driveSilent();
      Serial.printf("  -> D8 = %s (ถ้าเสียงหยุด = นี่คือขั้วที่ถูก)\n",
                    (mode == M_SILENT_HIGH) ? "HIGH" : "LOW");
      break;
    case M_TONE:
      driveTone();
      Serial.printf("  -> tone(D8, %u Hz) : ต้องได้ยินเสียง\n", freq);
      break;
    case M_ALT:
      altHigh = true;
      altMs = millis();
      noTone(PIN_BUZZER);
      pinMode(PIN_BUZZER, OUTPUT);
      digitalWrite(PIN_BUZZER, HIGH);
      Serial.println(F("  -> สลับ HIGH/LOW ทุก 2 วิ : ฟังว่าตอนไหนเงียบ"));
      break;
  }
}

void status() {
  int lvl = digitalRead(PIN_BUZZER);
  Serial.println(F("--------------- สถานะ ---------------"));
  Serial.printf(" โหมด   : %s\n", modeName(mode));
  Serial.printf(" ความถี่ : %u Hz\n", freq);
  Serial.printf(" D8 อ่าน : %d (%s) | LED D4 = %d\n", lvl, lvl ? "HIGH" : "LOW",
                digitalRead(PIN_LED));
  Serial.printf(" เวลารัน : %.1f วิ\n", (millis() - bootMs) / 1000.0f);
  Serial.println(F("-------------------------------------"));
}

void menu() {
  Serial.println();
  Serial.println(F(" คำสั่ง: 0=D8 HIGH  1=D8 LOW  t=tone  a=สลับ HIGH/LOW  f=ความถี่  s=สถานะ  h=เมนู"));
}

void handleSerial() {
  while (Serial.available()) {
    char c = Serial.read();
    switch (c) {
      case '0':
        mode = M_SILENT_HIGH; applyMode(); break;
      case '1':
        mode = M_SILENT_LOW;  applyMode(); break;
      case 't': case 'T':
        mode = M_TONE; applyMode(); break;
      case 'a': case 'A':
        mode = M_ALT; applyMode(); break;
      case 'f': case 'F': {
        static uint8_t i = 0;
        i = (i + 1) % (sizeof(kFreqs) / sizeof(kFreqs[0]));
        freq = kFreqs[i];
        Serial.printf("  เปลี่ยนความถี่ -> %u Hz (ฟังว่าเสียงดังสุดที่ความถี่ไหน)\n", freq);
        if (mode == M_TONE) driveTone();
        break;
      }
      case 's': case 'S': status(); break;
      case 'h': case 'H': case '?': menu(); break;
      default: break;     // ข้าม \r \n และตัวอักษรอื่น
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(400);

  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, LOW);
  pinMode(PIN_BUZZER, OUTPUT);

  bootMs = millis();
  altMs = lastStatusMs = bootMs;

  Serial.println();
  Serial.println(F("=== MedBox: buzzer test (D8 / GPIO15) ==="));
  Serial.println(F("  ต่อ: VCC->VIN (5V)   GND->G   I-O->D8"));
  Serial.println(F("  ค่าเริ่มต้น = D8 HIGH (เงียบ ถ้าโมดูล trigger ด้วย LOW)"));
  Serial.println(F("  - ถ้าตอนนี้เสียงหยุด = โมดูล active-LOW  -> ตั้ง BUZZER_ACTIVE_LOW 1 ใน config.h"));
  Serial.println(F("  - ถ้าตอนนี้ยังดัง    = โมดูล active-HIGH -> พิมพ์ 1 (D8=LOW = เงียบ)"));
  applyMode();
  menu();
  Serial.println();
}

void loop() {
  handleSerial();

  uint32_t now = millis();

  if (mode == M_ALT && now - altMs >= ALT_MS) {
    altMs = now;
    altHigh = !altHigh;
    noTone(PIN_BUZZER);
    pinMode(PIN_BUZZER, OUTPUT);
    digitalWrite(PIN_BUZZER, altHigh ? HIGH : LOW);
    Serial.printf("  D8 = %-4s (%.1fs) — ตอนนี้%s\n",
                  altHigh ? "HIGH" : "LOW", (now - bootMs) / 1000.0f,
                  altHigh ? "ดังไหม?" : "เงียบไหม?");
  }

  if (now - lastStatusMs >= STATUS_MS) {
    lastStatusMs = now;
    if (mode == M_ALT) {
      Serial.printf("    [%6.1fs] D8=%s\n", (now - bootMs) / 1000.0f, altHigh ? "HIGH" : "LOW");
    }
  }

  delay(10);
}
