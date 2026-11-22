/*
 * 02_calibrate_hx711.ino — คาลิเบรต load cell + HX711 (ESP8266 / NodeMCU v2)
 * ---------------------------------------------------------------------------
 * ขา: DT -> D5 (GPIO14), SCK -> D6 (GPIO12), VCC ตามบอร์ด HX711, GND ร่วม
 *
 * วิธีใช้
 *  1) อัปโหลดสเก็ตช์นี้ เปิด Serial Monitor 115200 (เลือก "Newline")
 *  2) เอายาทั้งหมดออกให้ถาดว่าง แล้วพิมพ์  t   <Enter>   (tare = ตั้งศูนย์)
 *  3) วางตุ้มน้ำหนักที่รู้ค่า เช่น 100 g แล้วพิมพ์  c   <Enter>
 *     (ถ้าใช้ตุ้มอื่น เช่น 200 g ให้พิมพ์  w 200  ก่อน แล้วค่อย  c)
 *  4) คัดลอกค่าที่ได้ไปใส่ config.h
 *       #define LOADCELL_CALIBRATION  <ค่าที่พิมพ์>
 *       #define EMPTY_TRAY_WEIGHT_G   0.0     (เพราะ tare แล้ว)
 *  5) อยากได้น้ำหนักยาต่อเม็ด: วางยา 10 เม็ดบนถาด แล้วพิมพ์  p 10
 *       -> คัดลอกไปใส่ PILL_WEIGHT_G
 *
 * คำสั่ง: t = tare | c = คาลิเบรต | w <กรัม> = ตั้งน้ำหนักอ้างอิง
 *         p <จำนวนเม็ด> = หาน้ำหนักต่อเม็ด | r = อ่านน้ำหนัก | s = อ่านค่าดิบ
 */
#include <HX711.h>

#define PIN_HX711_DT   D5   // GPIO14 (ยืนยันจาก self-test รอบ 2: DT=D5 / SCK=D6)
#define PIN_HX711_SCK  D6   // GPIO12

HX711 scale;
float knownWeight = 100.0f;   // น้ำหนักอ้างอิง (กรัม) — เปลี่ยนด้วยคำสั่ง w
float calFactor   = 0.0f;     // counts ต่อกรัม
bool  calibrated  = false;

String line;

void menu() {
  Serial.println();
  Serial.println(F("=== MedBox: HX711 calibration ==="));
  Serial.println(F("  t          tare (ถาดว่าง)"));
  Serial.println(F("  w <กรัม>   ตั้งน้ำหนักอ้างอิง เช่น w 100"));
  Serial.println(F("  c          คาลิเบรตด้วยน้ำหนักอ้างอิงที่วางอยู่"));
  Serial.println(F("  p <เม็ด>   หาน้ำหนักยาต่อเม็ด เช่น p 10"));
  Serial.println(F("  r          อ่านน้ำหนัก (กรัม)"));
  Serial.println(F("  s          อ่านค่าดิบ (raw)"));
  Serial.printf("  น้ำหนักอ้างอิงปัจจุบัน = %.1f g\n", knownWeight);
}

void doTare() {
  Serial.println(F("กำลัง tare... (ห้ามแตะถาด)"));
  scale.tare(30);
  long off = scale.get_offset();
  Serial.printf("[OK] tare แล้ว offset = %ld\n", off);
  Serial.println(F("     ต่อไปวางตุ้มน้ำหนักที่รู้ค่า แล้วพิมพ์ c"));
}

void doCalibrate() {
  if (knownWeight <= 0.0f) { Serial.println(F("[ERR] ตั้งน้ำหนักอ้างอิงก่อน: w 100")); return; }
  long raw = 0;
  int  n = 0;
  for (int i = 0; i < 20; i++) {
    uint32_t t0 = millis();
    while (!scale.is_ready() && millis() - t0 < 600) delay(5);
    if (!scale.is_ready()) continue;
    raw += scale.read();
    n++;
    delay(40);
  }
  if (n < 5) { Serial.println(F("[ERR] อ่านค่าไม่ได้ -> ตรวจสาย DT/SCK/VCC")); return; }

  long rawAvg = raw / n;
  long offset = scale.get_offset();
  long counts = rawAvg - offset;
  if (counts <= 0) {
    Serial.printf("[ERR] counts = %ld (<=0) -> วางของหนักขึ้น หรือ tare ใหม่ (t)\n", counts);
    return;
  }
  calFactor = (float)counts / knownWeight;
  calibrated = true;
  scale.set_scale(calFactor);

  Serial.printf("[OK] raw_avg=%ld offset=%ld counts=%ld\n", rawAvg, offset, counts);
  Serial.printf("[OK] LOADCELL_CALIBRATION = %.4f\n", calFactor);
  Serial.println(F("     >>> นำค่านี้ไปใส่ firmware/esp8266_medbox/config.h"));
  Serial.println(F("     >>> และตั้ง EMPTY_TRAY_WEIGHT_G = 0.0"));
}

void doPillWeight(float pills) {
  if (!calibrated) { Serial.println(F("[ERR] คาลิเบรตก่อน (t แล้ว c)")); return; }
  if (pills <= 0.0f) { Serial.println(F("[ERR] ระบุจำนวนเม็ด เช่น p 10")); return; }
  float g = scale.get_units(20);
  if (g <= 0.0f) { Serial.println(F("[ERR] น้ำหนัก <= 0 -> วางยาบนถาดก่อน")); return; }
  Serial.printf("[OK] น้ำหนักรวม %.2f g / %.0f เม็ด -> PILL_WEIGHT_G = %.4f\n",
                g, pills, g / pills);
}

void doRead() {
  if (!calibrated) { Serial.println(F("[WARN] ยังไม่คาลิเบรต -> แสดงค่าดิบ")); doRaw(); return; }
  float g = scale.get_units(10);
  Serial.printf("[READ] %.2f g\n", g);
}

void doRaw() {
  Serial.printf("[RAW] %ld  (offset=%ld)\n", scale.read(), scale.get_offset());
}

void handleLine(String cmd) {
  cmd.trim();
  if (cmd.length() == 0) return;
  char c = cmd.charAt(0);
  String arg = cmd.substring(1);
  arg.trim();

  switch (c) {
    case 't': case 'T': doTare(); break;
    case 'c': case 'C': doCalibrate(); break;
    case 'w': case 'W':
      knownWeight = arg.toFloat();
      Serial.printf("[OK] น้ำหนักอ้างอิง = %.1f g\n", knownWeight);
      break;
    case 'p': case 'P':
      if (arg.length() == 0) { Serial.println(F("ใช้: p <จำนวนเม็ด> เช่น p 10")); break; }
      doPillWeight(arg.toFloat());
      break;
    case 'r': case 'R': doRead(); break;
    case 's': case 'S': doRaw(); break;
    case 'h': case 'H': case '?': menu(); break;
    default: Serial.printf("ไม่รู้จักคำสั่ง '%s' (พิมพ์ h ดูเมนู)\n", cmd.c_str()); break;
  }
}

void setup() {
  Serial.begin(115200);
  delay(400);
  Serial.println();
  scale.begin(PIN_HX711_DT, PIN_HX711_SCK);

  uint32_t t0 = millis();
  while (!scale.is_ready() && millis() - t0 < 3000) delay(20);
  if (!scale.is_ready()) {
    Serial.println(F("[FAIL] HX711 ไม่ตอบ"));
    Serial.println(F("       ตรวจ: VCC/GND, DT->D5, SCK->D6, บอร์ดแดงต้องใช้ 5V + level shifter"));
  } else {
    Serial.println(F("[OK] HX711 พร้อมใช้งาน"));
  }
  menu();
}

void loop() {
  while (Serial.available()) {
    char ch = (char)Serial.read();
    if (ch == '\n' || ch == '\r') {
      if (line.length()) { handleLine(line); line = ""; }
    } else if (line.length() < 32) {
      line += ch;
    }
  }

  static uint32_t last = 0;
  if (millis() - last >= 2000) {
    last = millis();
    if (scale.is_ready()) {
      if (calibrated) Serial.printf("[alive] %.2f g\n", scale.get_units(5));
      else            Serial.printf("[alive] raw=%ld\n", scale.read());
    } else {
      Serial.println(F("[alive] HX711 not ready"));
    }
  }
  delay(10);
}
