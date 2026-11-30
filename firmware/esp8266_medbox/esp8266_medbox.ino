/*
 * esp8266_medbox.ino — กล่องยาแจ้งเตือน (เฟิร์มแวร์หลัก)
 * ------------------------------------------------------
 * ทำงานตาม flowchart.txt:
 *   WiFi + NTP/RTC -> โหมดประหยัดพลังงาน 30 วิ -> ถึงเวลายา?
 *     -> Buzzer + LED + Telegram/LINE -> รอการตอบสนอง
 *        |- กด Snooze  -> เลื่อน 15 นาที -> ปิดเสียงชั่วคราว
 *        |- กดรับยา    -> สแกนหน้ายืนยัน -> ผ่าน: บันทึก + หักยา -1
 *        |                              -> ไม่ผ่าน 3 ครั้ง: แจ้งผู้ดูแล กลับไปรอ
 *        '- ไม่ตอบ 15 นาที -> ลืมกิน -> บันทึก + แจ้งผู้ดูแล + ปิดเสียง + หักยา -1
 *   พร้อม: แจ้งยาใกล้หมด / แบตต่ำ / สรุปรายวัน 21:00
 */
#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Wire.h>
#include <RTClib.h>
#include <Adafruit_SSD1306.h>
#include <HX711.h>
#include <ArduinoJson.h>
#include <time.h>
#include <LittleFS.h>
#include "config.h"

// ---------------------------------------------------------------- Message Queue (async HTTP)
struct QueuedMessage {
  char payload[MSG_MAX_LEN];
  bool inUse = false;
  uint8_t type = 0;  // 0=Telegram, 1=Backend event, 2=Local log sync
};

static QueuedMessage msgQueue[MSG_QUEUE_SIZE];
static uint8_t msgQueueHead = 0, msgQueueTail = 0, msgQueueCount = 0;

// ---------------------------------------------------------------- TLS Certificates
#if TLS_VERIFY_ENABLED
static const char *telegramRootCA = TELEGRAM_ROOT_CA;
static const char *backendRootCA  = BACKEND_ROOT_CA;
#endif

// ---------------------------------------------------------------- Local Log Rate Limiting
static uint32_t lastLocalLogMs[16] = {0};  // per event type (rough hash)
static const char *localLogTypes[] = {
  "boot", "remind", "remind_again", "taken", "taken_button", "missed",
  "snooze", "face_fail", "face_mismatch", "low_stock", "low_battery",
  "daily_summary", "time_invalid", "time_fixed", "ir_present", "ir_absent",
  "ir_stuck", "ir_ok", "ir_recal", "ir_latch_timeout", "schedule_sync"
};

// ---------------------------------------------------------------- อุปกรณ์
RTC_DS3231 rtc;
bool rtcOk = false;

Adafruit_SSD1306 oled(128, 64, &Wire, -1);
bool oledOk = false;

HX711 scale;
bool scaleOk = false;

enum MedState : uint8_t { ST_IDLE, ST_REMIND, ST_WAIT_RESPONSE, ST_VERIFY_FACE };
MedState state = ST_IDLE;

// ---------------------------------------------------------------- สถานะยา
// ★ ตารางยาที่ใช้จริง: เริ่มจาก DOSE_SCHEDULE_DEFAULT (config.h) แล้วดึงจาก backend ทับได้
//   -> แก้ตารางผ่านหน้าเว็บ /schedule ของเซิร์ฟเวอร์ได้ ไม่ต้องแฟลชใหม่
DoseSlot doseSchedule[DOSE_MAX];
uint8_t  doseCount = 0;
bool     doseDone[DOSE_MAX];
bool     doseMissed[DOSE_MAX];
int8_t   activeSlot = -1;
int8_t   snoozeSlot = -1;
uint32_t snoozeUntilSec = 0;
uint32_t remindStartedMs = 0;
uint32_t lastRemindMs = 0;
uint32_t lastFaceTryMs = 0;
uint8_t  faceTries = 0;

uint16_t pillsRemaining = PILLS_INITIAL;
uint8_t  takenToday = 0, missedToday = 0, snoozeToday = 0;
int32_t  todayKey = -1;
bool     summarySent = false;
bool     lowStockWarned = false;
bool     batteryWarned = false;

bool     wifiOk = false;
uint32_t lastOledMs = 0, lastTgPollMs = 0, lastCheckMs = 0;
long     tgLastUpdate = 0;
bool     timeValid = false;   // true เมื่อเวลาถูกต้องแล้ว (RTC valid หรือ NTP synced)

// ---------------------------------------------------------------- util
String two(int v) { return (v < 10) ? ("0" + String(v)) : String(v); }

// snprintf helper for fixed buffers
inline void fmt2(char *buf, size_t len, int v) {
  snprintf(buf, len, "%02d", v);
}

bool rtcTimeValid(const DateTime &d) { return d.year() >= RTC_MIN_YEAR; }

bool ntpTimeValid() { return time(nullptr) >= 1700000000UL; }  // epoch >= 2024-01-01

// อัปเดต flag timeValid (เรียกใน loop หลัง ntpTick)
void updateTimeValidity() {
  if (rtcOk && rtcTimeValid(rtc.now())) {
    timeValid = true;
  } else if (ntpTimeValid()) {
    timeValid = true;
  } else {
    timeValid = false;
  }
}

// ---------------------------------------------------------------- Message Queue (async HTTP)
bool msgQueuePush(const char *payload, uint8_t type) {
  if (msgQueueCount >= MSG_QUEUE_SIZE) return false;  // queue full
  QueuedMessage &slot = msgQueue[msgQueueTail];
  strncpy(slot.payload, payload, MSG_MAX_LEN - 1);
  slot.payload[MSG_MAX_LEN - 1] = '\0';
  slot.type = type;
  slot.inUse = true;
  msgQueueTail = (msgQueueTail + 1) % MSG_QUEUE_SIZE;
  msgQueueCount++;
  return true;
}

bool msgQueuePop(QueuedMessage &out) {
  if (msgQueueCount == 0) return false;
  out = msgQueue[msgQueueHead];
  msgQueue[msgQueueHead].inUse = false;
  msgQueueHead = (msgQueueHead + 1) % MSG_QUEUE_SIZE;
  msgQueueCount--;
  return true;
}

// ประมวลผลคิวข้อความ (เรียกใน loop 1 วิ) - non-blocking
void msgQueueTick() {
  if (msgQueueCount == 0) return;
  if (!wifiOk) return;  // รอ WiFi

  QueuedMessage msg;
  if (!msgQueuePop(msg)) return;

  WiFiClientSecure client;
#if TLS_VERIFY_ENABLED
  if (msg.type == 0 && strlen(telegramRootCA) > 0) {
    X509List *cert = new X509List(telegramRootCA);
    client.setTrustAnchors(cert);
  } else if (msg.type == 1 && strlen(backendRootCA) > 0) {
    X509List *cert = new X509List(backendRootCA);
    client.setTrustAnchors(cert);
  } else {
    client.setInsecure();  // fallback
  }
#else
  client.setInsecure();
#endif
  client.setBufferSizes(512, 512);

  HTTPClient http;
  http.setTimeout(8000);

  char url[160];
  if (msg.type == 0) {  // Telegram
    snprintf(url, sizeof(url), "https://api.telegram.org/bot%s/sendMessage", TELEGRAM_BOT_TOKEN);
  } else if (msg.type == 1) {  // Backend event
    snprintf(url, sizeof(url), "%s", BACKEND_URL);
  } else {  // Local log sync
    String backendBase = String(BACKEND_URL);
    int apiPos = backendBase.indexOf("/api/");
    if (apiPos > 0) backendBase = backendBase.substring(0, apiPos);
    snprintf(url, sizeof(url), "%s/api/local-logs", backendBase.c_str());
  }

  if (!http.begin(client, url)) {
    Serial.printf("[MSG] HTTP begin failed for type %u\n", msg.type);
    return;
  }
  http.addHeader("Content-Type", "application/json");

  int code = http.POST(msg.payload);
  Serial.printf("[MSG] type=%u POST -> %d\n", msg.type, code);
  http.end();

  // ถ้าส่ง backend สำเร็จ และมี local log ค้าง -> ลอง sync
  if (msg.type == 1 && (code == 200 || code == 201)) {
    File f = LittleFS.open("/local_events.jsonl", "r");
    if (f) { f.close(); syncLocalEventsToBackend(); }
  }
}

// Hash ชนิด event เป็น index 0-15 สำหรับ rate limiting
uint8_t eventTypeHash(const char *type) {
  uint32_t h = 0;
  while (*type) h = h * 31 + *type++;
  return h % 16;
}

DateTime nowTime() {
  if (rtcOk) {
    DateTime r = rtc.now();
    if (rtcTimeValid(r)) return r;
  }
  time_t t = time(nullptr);
  return DateTime((uint32_t)(t + TZ_OFFSET_SEC));
}

uint16_t minutesOfDay(const DateTime &d) { return d.hour() * 60 + d.minute(); }
int32_t  dayKeyOf(const DateTime &d) { return (int32_t)d.year() * 10000 + d.month() * 100 + d.day(); }

// BUZZER_ACTIVE_LOW = 0 : ดังเมื่อขา HIGH -> ใช้ tone() (บัซเซอร์ 2 ขา/โมดูล active-HIGH)
// BUZZER_ACTIVE_LOW = 1 : โมดูล trigger ด้วย LOW -> LOW=ดัง / HIGH=เงียบ (ขับระดับตรงๆ)
// ★ เรียกซ้ำได้ปลอดภัย: จำสถานะไว้ เปลี่ยนขาเฉพาะตอนสถานะเปลี่ยน
//   (เดิมเรียก tone() ทุก loop ทำให้ waveform รีสตาร์ทตลอด -> เสียงเพี้ยน/กระตุก เหมือน "เสียงเปลี่ยน")
void buzzer(bool on) {
  static bool last = false;
  static bool known = false;
  if (known && on == last) return;
  known = true;
  last = on;
#if BUZZER_ACTIVE_LOW
  // active-LOW: LOW = ดัง (เสียงจากออสซิลเลเตอร์ในโมดูล) · HIGH = เงียบ
  // ★ ขับระดับตรงๆ ไม่ใช้ tone()/noTone():
  //   noTone() ของ core ESP8266 = stopWaveform() + digitalWrite(pin, 0) -> ขา LOW
  //   ซึ่งกับโมดูล active-LOW คือ "สั่งให้ดัง"  -> นี่คือสาเหตุ "บังแล้ว buzzer ไม่ดับ/ดังยาว"
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, on ? LOW : HIGH);
#if BUZZER_DEBUG_LOG
  Serial.printf("[BUZZ] %s -> D8=%s\n", on ? "ON" : "OFF", on ? "LOW" : "HIGH");
#endif
#else
  if (on) {
    pinMode(PIN_BUZZER, OUTPUT);
    tone(PIN_BUZZER, BUZZER_FREQ_HZ);
  } else {
    noTone(PIN_BUZZER);
    // ★ กันขาลอยค้าง HIGH: ขับ LOW ให้ชัด (active-HIGH = เงียบ)
    pinMode(PIN_BUZZER, OUTPUT);
    digitalWrite(PIN_BUZZER, LOW);
  }
#if BUZZER_DEBUG_LOG
  Serial.printf("[BUZZ] %s -> D8=%s\n", on ? "ON" : "OFF", on ? "tone" : "LOW");
#endif
#endif
}

// ---------------------------------------------------------------- ปุ่มกด
Btn btnTaken  = { PIN_BTN_TAKEN,  HIGH, 0 };
Btn btnSnooze = { PIN_BTN_SNOOZE, HIGH, 0 };

void btnBegin(Btn &b) {
  pinMode(b.pin, INPUT_PULLUP);
  b.last = digitalRead(b.pin);
  b.t = millis();
}

bool btnEdge(Btn &b) {
  int v = digitalRead(b.pin);
  if (v == b.last) return false;
  if (millis() - b.t < 30) return false;   // debounce
  b.t = millis();
  bool pressed = (v == LOW);
  b.last = v;
  return pressed;
}

// ---------------------------------------------------------------- IR sensor
// ใช้ยืนยันว่า "มีคนมาหน้ากล่อง" แล้วปิดเสียงเตือน (ตามตัวอย่าง IR_Sensor_example1)
bool     irPresent   = false;   // สถานะที่ผ่าน debounce แล้ว
bool     irSilenced  = false;   // ปิดเสียงเตือนเพราะตรวจพบคนแล้ว
bool     irDisabled  = false;   // เซนเซอร์ค้าง LOW ผิดปกติ -> ปิดฟังก์ชันปิดเสียง (กันเสียงเงียบตลอด)
uint32_t irLowSinceMs = 0;      // เวลาที่เริ่มอ่าน LOW ต่อเนื่อง (ใช้ตรวจจับค้าง)
uint32_t irRearmMs   = 0;       // เวลาที่คนเดินออก (ไว้หน่วงก่อนกลับมาเตือน)
uint32_t irSilencedMs = 0;      // เวลาที่เริ่มปิดเสียงด้วย IR (ใช้กับ IR_SILENCE_LATCH)
uint32_t lastIrLogMs = 0;
int      irBaseline   = -1;     // ค่า A0 ตอน "ยังไม่มีคน" (วัดเองตอนบูต — โหมด auto-baseline)
int      irLastAnalog = 0;      // ค่าดิบ A0 ล่าสุด (สำหรับ log/วินิจฉัย)
uint32_t lastIrDebugMs = 0;
uint8_t  irRecalCount  = 0;     // วัด baseline ใหม่ไปแล้วกี่ครั้ง (กันวัดซ้ำไม่จบ)

// แปลง "มีคน/ไม่มีคน" -> ระดับขา ตามขั้วของโมดูล (IR_ACTIVE_LOW)
int irLevel(bool present) {
  return present ? (IR_ACTIVE_LOW ? LOW : HIGH) : (IR_ACTIVE_LOW ? HIGH : LOW);
}

// วัด baseline: ค่า A0 ตอนยังไม่มีใครอยู่หน้ากล่อง
// ใช้ค่ามัธยฐาน (median) ของ 41 ตัวอย่าง ใน ~400 ms -> ทน noise/spike ได้ดีกว่าค่าเฉลี่ย
void irCalibrateBaseline() {
#if IR_USE_ANALOG && IR_ANALOG_AUTO_BASELINE && IR_ENABLED
  int s[41];
  for (int i = 0; i < 41; i++) { s[i] = analogRead(PIN_IR_SENSOR); delay(10); }
  for (int i = 1; i < 41; i++) {          // insertion sort (41 ตัวเล็กมาก)
    int k = s[i], j = i - 1;
    while (j >= 0 && s[j] > k) { s[j + 1] = s[j]; j--; }
    s[j + 1] = k;
  }
  irBaseline = s[20];
  Serial.printf("[IR] baseline A0 = %d (min=%d max=%d)\n", irBaseline, s[0], s[40]);
  // ★ ค่า 1024 = OUT อยู่ที่ระดับ 3.3V (ไม่มีคน) = ปกติของโมดูลนี้ (ไม่ใช่ความผิดพลาด)
  // ★ ค่า 10-20 = ขาลอย (ไม่มีสัญญาณเข้า) = ตรวจสาย OUT->A0
  if (irBaseline >= 10 && irBaseline <= 30) {
    Serial.println(F("[IR] !! baseline ~10-20 = ขา A0 ลอย (ไม่มีสัญญาณเข้า) — ตรวจสาย OUT->A0 / GND / VCC"));
    irBaseline = -1;  // ไม่ใช้ baseline นี้ รอการต่อสายจริง
  } else if (irBaseline < 40) {
    Serial.println(F("[IR] !! baseline ต่ำผิดปกติ (~0) — OUT อาจถูกดึงลง GND หรือยังไม่ได้ต่อสาย"));
    Serial.println(F("[IR]    ตรวจสาย OUT->A0 / GND / VCC แล้วหมุน trimpot ให้ LED ติดตอนเอามือบัง"));
  } else if (irBaseline >= 1000) {
    Serial.println(F("[IR] baseline อยู่ระดับสูงสุด (OUT ~3.3V) = ปกติ · เอามือบังแล้วค่าต้องลดลงมากกว่า delta"));
  }
#else
  irBaseline = -1;
#endif
}

// อ่านค่าดิบของขา IR (รองรับทั้ง D7 = digital และ A0 = analog)
int irReadRaw() {
#if IR_USE_ANALOG
  int a = analogRead(PIN_IR_SENSOR);
  irLastAnalog = a;
#if IR_ANALOG_AUTO_BASELINE
  if (irBaseline >= 0) {
    int diff  = (a > irBaseline) ? (a - irBaseline) : (irBaseline - a);
    int enter = IR_ANALOG_DELTA;
    int exitD = (IR_ANALOG_DELTA * IR_ANALOG_EXIT_PCT) / 100;
    // มีคนค้างอยู่แล้ว -> ต้องกลับมาใกล้ baseline จริง ๆ กว่าจะนับว่าว่าง (hysteresis)
    return irLevel(diff >= (irPresent ? exitD : enter));
  }
  return irLevel(false);              // ยังไม่วัด baseline -> ถือว่ายังไม่มีคน
#else
  // hysteresis: ค่าแกว่งรอบ threshold ไม่ให้สถานะสลับไปมา (เสียงกระตุก + log ถี่)
  int th = IR_ANALOG_THRESHOLD + (irPresent ? IR_ANALOG_HYST : -IR_ANALOG_HYST);
  return (a > th) ? HIGH : LOW;
#endif
#else
  return digitalRead(PIN_IR_SENSOR);
#endif
}

void irBegin() {
#if IR_ENABLED
#if !IR_USE_ANALOG
  pinMode(PIN_IR_SENSOR, INPUT_PULLUP);   // pull-up ภายในกันขาลอย (เฉพาะขาดิจิทัล)
#endif
  irCalibrateBaseline();
  int v = irReadRaw();
  irPresent = (v == irLevel(true));
#if IR_USE_ANALOG && IR_ANALOG_AUTO_BASELINE
  Serial.printf("[IR] เริ่มทำงาน ขา %d (analog | baseline=%d delta=%d exit=%d%% | %s)\n",
                PIN_IR_SENSOR, irBaseline, IR_ANALOG_DELTA, IR_ANALOG_EXIT_PCT,
                IR_ACTIVE_LOW ? "active LOW" : "active HIGH");
#else
  Serial.printf("[IR] เริ่มทำงาน ขา %d (%s, idle=%d, %s)\n", PIN_IR_SENSOR,
                IR_USE_ANALOG ? "analog" : "digital", v,
                IR_ACTIVE_LOW ? "active LOW" : "active HIGH");
#endif
  if (irPresent) {
    Serial.println(F("[IR] !! อ่านค่า \"มีคน\" ตั้งแต่เปิดเครื่อง - ถ้าไม่ควรมีคน ให้ตรวจสาย OUT/GND/trimpot"));
    Serial.printf("[IR] ถ้าค่าค้างเกิน %lu วิ ระบบจะปิดการใช้ IR อัตโนมัติ (กันเสียงเตือนถูกปิดตลอด)\n",
                  (unsigned long)(IR_STUCK_MS / 1000UL));
  }
#else
  Serial.println("[IR] ปิดใช้งาน (IR_ENABLED false)");
#endif
}

// คืนค่า true เมื่อยืนยันว่ามีคนอยู่หน้ากล่อง (มี debounce ในตัว)
bool irPoll() {
#if IR_ENABLED
  static int      lastRaw = -1;
  static uint32_t lastChange = 0;
  int v = irReadRaw();

#if IR_DEBUG_LOG
  // log ค่าดิบทุก 1 วิ -> ใช้จูน/ตรวจว่าบังมือแล้วค่าวิ่งจริงไหม
  if (millis() - lastIrDebugMs >= 1000) {
    lastIrDebugMs = millis();
    int diff = (irBaseline >= 0) ? (irLastAnalog > irBaseline ? irLastAnalog - irBaseline
                                                             : irBaseline - irLastAnalog) : -1;
    Serial.printf("[IR] A0=%4d b=%4d d=%4d %s\n", irLastAnalog, irBaseline, diff,
                  irPresent ? "PRESENT" : "clear");
  }
#endif

  if (v != lastRaw) { lastRaw = v; lastChange = millis(); return irPresent; }
  if (millis() - lastChange < IR_CONFIRM_MS) return irPresent;
  bool now = (v == irLevel(true));
  if (now != irPresent) {
    irPresent = now;
    Serial.printf("[IR] %s\n", now ? "ตรวจพบคน" : "ไม่พบคนแล้ว");
  }
#else
  irPresent = false;
#endif
  return irPresent;
}

void irSilenceAlarm() {
  if (irSilenced) return;
  if (irDisabled) return;          // เซนเซอร์ค้างอยู่ -> ไม่ใช้ปิดเสียง
  irSilenced = true;
  irSilencedMs = millis();
  irRearmMs = 0;
  buzzer(false);
  digitalWrite(PIN_LED, LOW);

  DateTime n = nowTime();
  String msg = "👤 ตรวจพบผู้ใช้อยู่หน้ากล่อง -> ปิดเสียงเตือนชั่วคราว";
  if (activeSlot >= 0) msg += String("\nมื้อยา: ") + doseSchedule[activeSlot].label;
  msg += "\nเวลา " + two(n.hour()) + ":" + two(n.minute());
  msg += IR_SILENCE_LATCH ? "\n(เสียงจะไม่กลับมาดังเอง — กด \"รับยา\" เพื่อบันทึกการกิน)"
                          : "\n(ถอยออกจากกล่อง 5 วิ เสียงจะกลับมาเตือน)";
  msg += "\nกดปุ่ม \"รับยา\" เมื่อกินยาแล้ว";
  tgSend(msg);
  logEvent("ir_present", msg);
  Serial.println("[IR] ปิดเสียงเตือนเพราะตรวจพบคน");
  updateDisplay();
}

void irResumeAlarm() {
  if (!irSilenced) return;
  irSilenced = false;
  irSilencedMs = 0;
  irRearmMs = 0;
  if (state == ST_WAIT_RESPONSE) {
    buzzer(true);
    lastRemindMs = millis();      // เริ่มนับเตือนซ้ำใหม่ ไม่ให้ยิง Telegram ทันที
    Serial.println("[IR] กลับมาเปิดเสียงเตือนอีกครั้ง");
    logEvent("ir_absent", "กลับมาเปิดเสียงเตือน (เซนเซอร์ไม่เห็นคนแล้ว / ครบเวลาปิดเสียง)");
  }
  updateDisplay();
}

// เรียกทุก loop: จัดการตอนมีคนมา/คนออก
void handleIr() {
#if IR_ENABLED
  bool was = irPresent;
  irPoll();

  // ---- ตรวจเซนเซอร์ค้าง (อ่าน "มีคน" ตลอดเวลา) เพื่อไม่ให้เสียงเตือนถูกปิดถาวร ----
  bool inAlarm = (state == ST_REMIND || state == ST_WAIT_RESPONSE || state == ST_VERIFY_FACE);
  if (irPresent && !inAlarm && !irDisabled) {
    if (irLowSinceMs == 0) irLowSinceMs = millis();
    else if (millis() - irLowSinceMs >= IR_STUCK_MS) {
      // ก่อนปิด IR ลองวัด baseline ใหม่ก่อน (อาจมีของวางบังหน้าเซนเซอร์ตอนบูต ทำให้ baseline เพี้ยน)
      if (IR_ANALOG_AUTO_BASELINE && irRecalCount < 5) {
        irRecalCount++;
        int old = irBaseline;
        irLowSinceMs = 0;
        irCalibrateBaseline();
        Serial.printf("[IR] วัด baseline ใหม่ (%d -> %d) ครั้งที่ %u\n", old, irBaseline, irRecalCount);
        logEvent("ir_recal", "วัด baseline ของ IR ใหม่ (ค่าเดิมทำให้อ่านเป็น \"มีคน\" ค้าง)");
        updateDisplay();
      } else {
        irDisabled = true;
        if (irSilenced) irResumeAlarm();     // คืนเสียงเตือนทันที
        String m = "⚠️ เซนเซอร์ IR อ่านค่า \"มีคน\" ค้างต่อเนื่อง — ปิดการใช้ IR ชั่วคราว "
                   "เพื่อไม่ให้เสียงเตือนถูกปิดตลอดเวลา\nตรวจสาย/trimpot หรือถอดโมดูลออก";
        tgSend(m);
        logEvent("ir_stuck", m);
        Serial.println("[IR] ค่าค้าง (LOW ต่อเนื่อง) -> ปิดฟังก์ชันปิดเสียงด้วย IR");
        updateDisplay();
      }
    }
  } else if (!irPresent) {
    irLowSinceMs = 0;
    irRecalCount = 0;
    if (irDisabled) {
      irDisabled = false;
      Serial.println("[IR] ค่ากลับมาปกติ -> เปิดฟังก์ชันปิดเสียงด้วย IR อีกครั้ง");
      logEvent("ir_ok", "เซนเซอร์ IR กลับมาทำงานปกติ");
      updateDisplay();
    }
  }

  if (irDisabled) return;

  if (irPresent && !was) {
    lastIrLogMs = millis();
    if (state == ST_REMIND || state == ST_WAIT_RESPONSE || state == ST_VERIFY_FACE) {
      irSilenceAlarm();
    } else {
      // มีคนมาดูกล่องตอนไม่ได้เตือน: แค่บันทึกไว้ ไม่ต้องทำอะไร
      logEvent("ir_present", "ตรวจพบผู้ใช้หน้ากล่อง (ไม่ได้อยู่ในช่วงเตือน)");
    }
  } else if (!irPresent && was) {
    if (IR_SILENCE_LATCH) {
      // ล็อกไว้: ถอยมือแล้วก็ไม่กลับมาเตือนเอง (ต้องกด "รับยา"/"snooze" เท่านั้น)
      if (irSilenced) logEvent("ir_absent", "ถอยมือแล้ว แต่ยังปิดเสียงค้างไว้ (latch) — รอผู้ใช้กดรับยา");
      else            logEvent("ir_absent", "ไม่พบผู้ใช้หน้ากล่องแล้ว");
    } else {
      if (irSilenced && state == ST_WAIT_RESPONSE) irRearmMs = millis();
      else logEvent("ir_absent", "ไม่พบผู้ใช้หน้ากล่องแล้ว");
    }
  }

  if (IR_SILENCE_LATCH) {
    // กันลืม: ถ้าเงียบค้างนานเกิน IR_LATCH_MAX_MS โดยไม่มีใครกดรับยา -> เตือนกลับมา (0 = ไม่จำกัด)
    if (irSilenced && (IR_LATCH_MAX_MS) > 0 && state == ST_WAIT_RESPONSE &&
        millis() - irSilencedMs >= (unsigned long)(IR_LATCH_MAX_MS)) {
      Serial.println("[IR] ปิดเสียงค้างเกินกำหนด -> กลับมาเตือนอีกครั้ง");
      logEvent("ir_latch_timeout", "ปิดเสียงด้วย IR ค้างเกินกำหนด กลับมาเตือนอีกครั้ง");
      irResumeAlarm();
    }
  } else {
    if (irRearmMs && millis() - irRearmMs >= IR_REARM_MS) irResumeAlarm();
  }

  // กันเหนียว: ถ้าอยู่นิ่ง ๆ หน้ากล่องนาน ๆ ให้ปิดเสียงซ้ำ (กรณีมีคนกด reset/ไฟกระพริบ)
  if (irPresent && irSilenced && state == ST_WAIT_RESPONSE &&
      millis() - lastIrLogMs > 60000UL) {
    lastIrLogMs = millis();
    buzzer(false);
    digitalWrite(PIN_LED, LOW);
  }
#endif
}

// ---------------------------------------------------------------- Telegram (Bot API ตรง)
bool tgEnabled() {
  return strlen(TELEGRAM_BOT_TOKEN) > 10 && strlen(TELEGRAM_CHAT_ID) > 0;
}

void tgSend(const char *text) {
  if (!tgEnabled()) { Serial.println("[TG] ปิดอยู่ (ไม่ตั้ง token/chat id)"); return; }
  JsonDocument doc;
  doc["chat_id"] = TELEGRAM_CHAT_ID;
  doc["text"] = text;
  char payload[MSG_MAX_LEN];
  size_t len = serializeJson(doc, payload, sizeof(payload));
  if (len == 0 || len >= sizeof(payload)) {
    Serial.println("[TG] payload too large");
    return;
  }
  if (!msgQueuePush(payload, 0)) {
    Serial.println("[TG] queue full, dropping message");
  }
}

// Overload for String
void tgSend(const String &text) {
  tgSend(text.c_str());
}

// ---------------------------------------------------------------- คำสั่ง Telegram (ขาเข้า)
String stateName() {
  switch (state) {
    case ST_IDLE:          return "ว่าง (รอเวลายา)";
    case ST_REMIND:        return "กำลังเตือน";
    case ST_WAIT_RESPONSE: return "กำลังเตือน (รอตอบ)";
    case ST_VERIFY_FACE:   return "รอสแกนใบหน้า";
  }
  return "?";
}

String statusText() {
  DateTime t = nowTime();
  String s = "📋 สถานะกล่องยา\n";
  s += "เวลา: " + two(t.hour()) + ":" + two(t.minute()) + "  " +
       two(t.day()) + "/" + two(t.month()) + "/" + String(t.year());
  if (!rtcTimeValid(t)) s += " (ยังไม่ซิงค์)";
  s += "\nสถานะ: " + stateName();
  s += "\nยาคงเหลือ: " + String(pillsRemaining) + " เม็ด";
  if (scaleOk && LOADCELL_CALIBRATION > 0.0f) s += " (จากน้ำหนักจริง)";
  s += "\nวันนี้: กิน " + String(takenToday) + " | ข้าม " + String(missedToday) +
       " | เลื่อน " + String(snoozeToday);
  s += "\nWiFi: " + String(wifiOk ? "ออนไลน์" : "ออฟไลน์");
  s += "\nIR: " + String(irSilenced ? (IR_SILENCE_LATCH ? "ปิดเสียงแล้ว (ค้าง รอกดรับยา)"
                                                        : "ปิดเสียงอยู่ (มีคนหน้าเครื่อง)")
                                   : (IR_ENABLED ? "พร้อม" : "ปิดใช้"));
  s += "\nโหมดเดโม: " + String(DEMO_MODE ? "เปิด" : "ปิด");
  uint16_t nowMin = minutesOfDay(t);
  for (uint8_t i = 0; i < doseCount; i++) {
    uint16_t slotMin = (uint16_t)doseSchedule[i].hour * 60 + doseSchedule[i].minute;
    if (!doseDone[i] && !doseMissed[i] && slotMin >= nowMin) {
      s += "\nมื้อถัดไป: " + two(doseSchedule[i].hour) + ":" + two(doseSchedule[i].minute) +
           " (" + String(doseSchedule[i].label) + ")";
      break;
    }
  }
  return s;
}

String helpText() {
  return String("🤖 คำสั่งที่ใช้ได้\n") +
         "• รับยา / taken — ยืนยันว่ากินยาแล้ว\n" +
         "• snooze / เลื่อน — เลื่อนเตือน " + String(SNOOZE_MINUTES) + " นาที\n" +
         "• เวลา / time — ดูเวลากล่องยา\n" +
         "• สถานะ / status — สรุปยาคงเหลือ + สถิติวันนี้\n" +
         "• ตาราง / schedule — ดูตารางยา + ดึงตารางใหม่จากเซิร์ฟเวอร์\n" +
         "• ทดสอบ / test — เริ่มเตือนทันที (ใช้สาธิต)";
}

// ---------------------------------------------------------------- ตารางยาจาก backend
void printSchedule() {
  for (uint8_t i = 0; i < doseCount; i++) {
    Serial.printf("[SCHED]   %u) %02u:%02u  %s\n", i,
                  doseSchedule[i].hour, doseSchedule[i].minute, doseSchedule[i].label);
  }
}

/** ใช้ตารางเริ่มต้นที่ฝังในเฟิร์มแวร์ (กรณีไม่มี WiFi/เซิร์ฟเวอร์) */
void applyDefaultSchedule() {
  uint8_t n = (uint8_t)DOSE_DEFAULT_COUNT;
  if (n > DOSE_MAX) n = DOSE_MAX;
  for (uint8_t i = 0; i < n; i++) {
    doseSchedule[i] = DOSE_SCHEDULE_DEFAULT[i];
    doseDone[i] = false;
    doseMissed[i] = false;
  }
  doseCount = n;
  Serial.printf("[SCHED] ใช้ตารางในเครื่อง %u มื้อ\n", doseCount);
  printSchedule();
}

/** ที่อยู่ดึงตาราง: SCHEDULE_URL ถ้าตั้งไว้ ไม่งั้นตัด /api/... ออกจาก BACKEND_URL */
String scheduleUrl() {
  if (strlen(SCHEDULE_URL) > 0) return String(SCHEDULE_URL);
  String b = String(BACKEND_URL);
  if (b.length() == 0) return String();
  int i = b.indexOf("/api/");
  if (i > 0) b = b.substring(0, i);
  return b + "/api/schedule";
}

/** ดึงตารางยาจากเซิร์ฟเวอร์ (200 + JSON ถูกต้องเท่านั้นถึงจะทับตารางเดิม) */
bool fetchSchedule(bool verbose) {
  if (!wifiOk) {
    if (verbose) Serial.println("[SCHED] offline -> ใช้ตารางในเครื่อง");
    return false;
  }
  String u = scheduleUrl();
  if (u.length() == 0) {
    if (verbose) Serial.println("[SCHED] ยังไม่ได้ตั้ง BACKEND_URL/SCHEDULE_URL");
    return false;
  }

  WiFiClient client;
  HTTPClient http;
  http.setTimeout(5000);
  if (!http.begin(client, u)) {
    Serial.println("[SCHED] begin() ไม่สำเร็จ");
    return false;
  }
  int code = http.GET();
  if (code != 200) {
    http.end();
    Serial.printf("[SCHED] GET %s -> %d\n", u.c_str(), code);
    return false;
  }
  String body = http.getString();
  http.end();

  JsonDocument doc;
  if (deserializeJson(doc, body)) {
    Serial.println("[SCHED] JSON เพี้ยน -> คงตารางเดิม");
    return false;
  }
  JsonArray arr = doc["schedule"].as<JsonArray>();
  if (arr.isNull() || arr.size() == 0) {
    Serial.println("[SCHED] ไม่มีรายการ -> คงตารางเดิม");
    return false;
  }

  uint8_t n = 0;
  for (JsonObject d : arr) {
    if (n >= DOSE_MAX) break;
    int h = d["hour"] | -1;
    int m = d["minute"] | -1;
    if (h < 0 || h > 23 || m < 0 || m > 59) continue;   // ข้ามรายการที่ผิดรูป
    doseSchedule[n].hour   = (uint8_t)h;
    doseSchedule[n].minute = (uint8_t)m;
    strncpy(doseSchedule[n].label, (const char *)(d["label"] | "Dose"), LABEL_LEN - 1);
    doseSchedule[n].label[LABEL_LEN - 1] = '\0';
    n++;
  }
  if (n == 0) {
    Serial.println("[SCHED] รายการที่ได้ใช้ไม่ได้เลย -> คงตารางเดิม");
    return false;
  }

  doseCount = n;
  for (uint8_t i = 0; i < doseCount; i++) { doseDone[i] = false; doseMissed[i] = false; }
  Serial.printf("[SCHED] ดึงจากเซิร์ฟเวอร์สำเร็จ %u มื้อ\n", doseCount);
  printSchedule();
  if (verbose) logEvent("schedule_sync", String("ดึงตารางยาจากเซิร์ฟเวอร์ ") + doseCount + " มื้อ");
  return true;
}

/** ข้อความตารางยาสำหรับ Telegram (มี ✅/❌ ของวันนี้ด้วย) */
String scheduleText() {
  String s = "🗓 ตารางยาที่ใช้อยู่ (" + String(doseCount) + " มื้อ/วัน)\n";
  for (uint8_t i = 0; i < doseCount; i++) {
    s += "• " + two(doseSchedule[i].hour) + ":" + two(doseSchedule[i].minute) + " — " +
         String(doseSchedule[i].label);
    if (doseDone[i])        s += "  ✅ กินแล้ว";
    else if (doseMissed[i]) s += "  ❌ ข้ามมื้อ";
    s += "\n";
  }
  s += "แก้ตารางได้ที่ http://<ไอพีเซิร์ฟเวอร์>/schedule";
  return s;
}

uint32_t lastScheduleSyncMs = 0;

/** ดึงตารางซ้ำเป็นระยะ (ไม่บล็อกงานหลัก) */
void scheduleTick() {
  if (millis() - lastScheduleSyncMs < SCHEDULE_REFRESH_MS) return;
  lastScheduleSyncMs = millis();
  fetchSchedule(false);
}

void tgPoll() {
  if (!tgEnabled()) return;
  if (millis() - lastTgPollMs < 3000) return;
  lastTgPollMs = millis();

  WiFiClientSecure client;
  client.setInsecure();
  client.setBufferSizes(512, 512);

  HTTPClient http;
  http.setTimeout(8000);
  String url = String("https://api.telegram.org/bot") + TELEGRAM_BOT_TOKEN +
               "/getUpdates?timeout=0&offset=" + String(tgLastUpdate + 1);
  if (!http.begin(client, url)) return;
  int code = http.GET();
  if (code != 200) { http.end(); return; }
  String body = http.getString();
  http.end();

  JsonDocument doc;
  if (deserializeJson(doc, body)) return;

  for (JsonObject msg : doc["result"].as<JsonArray>()) {
    long upd = msg["update_id"] | 0L;
    if (upd > tgLastUpdate) tgLastUpdate = upd;
    String chatId = String((long)(msg["message"]["chat"]["id"] | 0L));
    String text   = String((const char *)(msg["message"]["text"] | ""));
    if (chatId != String(TELEGRAM_CHAT_ID)) continue;
    text.toLowerCase();
    if (text.indexOf("รับยา") >= 0 || text.indexOf("taken") >= 0) {
      handleTakenPressed();
    } else if (text.indexOf("snooze") >= 0 || text.indexOf("เลื่อน") >= 0) {
      handleSnoozePressed();
    } else if (text.indexOf("เวลา") >= 0 || text.indexOf("time") >= 0) {
      DateTime t = nowTime();
      char buf[64];
      snprintf(buf, sizeof(buf), "🕒 เวลากล่องยา: %02d:%02d  %02d/%02d/%04d",
               t.hour(), t.minute(), t.day(), t.month(), t.year());
      String out = buf;
      if (!rtcTimeValid(t)) out += "\n⚠️ เวลายังไม่ถูก (รอ NTP/WiFi)";
      else if (!wifiOk)      out += "\n(ตอนนี้ offline ใช้เวลาจาก RTC)";
      tgSend(out);
    } else if (text.indexOf("ทดสอบ") >= 0 || text.indexOf("test") >= 0) {
      if (state == ST_IDLE) {
        startReminder(0);
        tgSend("🧪 โหมดทดสอบ: เริ่มเตือนมื้อ Morning 08:00 ทันที\n"
               "กดปุ่ม \"รับยา\" หรือพิมพ์ \"รับยา\" / \"snooze\" เพื่อทดสอบต่อ");
        logEvent("demo_remind", "เริ่มทดสอบการเตือนผ่านคำสั่ง Telegram");
      } else {
        tgSend("⚠️ ตอนนี้กำลังเตือนอยู่แล้ว — พิมพ์ \"รับยา\" หรือ \"snooze\" ก่อน");
      }
    } else if (text.indexOf("สถานะ") >= 0 || text.indexOf("status") >= 0) {
      tgSend(statusText());
    } else if (text.indexOf("ตาราง") >= 0 || text.indexOf("schedule") >= 0) {
      bool got = fetchSchedule(true);
      tgSend(String(got ? "🔄 ดึงตารางใหม่จากเซิร์ฟเวอร์แล้ว\n\n"
                        : "ℹ️ ใช้ตารางที่อยู่ในเครื่อง (ดึงจากเซิร์ฟเวอร์ไม่ได้)\n\n") + scheduleText());
    } else if (text.indexOf("ช่วย") >= 0 || text.indexOf("help") >= 0 || text.indexOf("เมนู") >= 0) {
      tgSend(helpText());
    }
  }
}

// ---------------------------------------------------------------- backend REST

// เขียน log เข้า LittleFS เมื่อออฟไลน์ (คงอยู่ได้หลายบูต) — มี rate limiting
void appendLocalLog(const char *type, const char *detail, uint16_t pills) {
  // Rate limiting: กันเขียน event ชนิดเดียวกันบ่อยเกินไป
  uint8_t idx = eventTypeHash(type);
  uint32_t now = millis();
  if (now - lastLocalLogMs[idx] < LOCAL_LOG_MIN_INTERVAL_MS) return;
  lastLocalLogMs[idx] = now;

  DateTime n = nowTime();
  char ts[25];
  snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d:%02d",
           n.year(), n.month(), n.day(), n.hour(), n.minute(), n.second());

  File f = LittleFS.open("/local_events.jsonl", "a");
  if (!f) {
    Serial.println("[FS] open local_events.jsonl failed");
    return;
  }
  // JSON line: {"device":"...","type":"...","detail":"...","pills":N,"time":"...","epoch":...}
  f.print("{\"device\":\"");
  f.print(WIFI_HOSTNAME);
  f.print("\",\"type\":\"");
  f.print(type);
  f.print("\",\"detail\":\"");
  f.print(detail);
  f.print("\",\"pills\":");
  f.print(pills);
  f.print(",\"time\":\"");
  f.print(ts);
  f.print("\",\"epoch\":");
  f.print(n.unixtime());
  f.println("}");
  f.close();
}

// อ่าน local events (สำหรับ sync กลับ backend หรือ API)
void readLocalEvents(JsonArray &arr) {
  File f = LittleFS.open("/local_events.jsonl", "r");
  if (!f) return;
  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) continue;
    JsonDocument doc;
    if (!deserializeJson(doc, line)) {
      arr.add(doc);
    }
  }
  f.close();
}

// ล้าง local events หลัง sync สำเร็จ
void clearLocalEvents() {
  LittleFS.remove("/local_events.jsonl");
}

void logEvent(const char *type, const String &detail) {
  DateTime n = nowTime();
  Serial.printf("[EVENT] %s | %s | pills=%u\n", type, detail.c_str(), pillsRemaining);

  // สร้าง JSON payload สำหรับ backend (ใช้ static buffer)
  JsonDocument doc;
  doc["device"] = WIFI_HOSTNAME;
  doc["type"]   = type;
  doc["detail"] = detail;
  doc["pills"]  = pillsRemaining;
  char ts[25];
  snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d:%02d",
           n.year(), n.month(), n.day(), n.hour(), n.minute(), n.second());
  doc["time"]  = ts;
  doc["epoch"] = n.unixtime();

  char payload[MSG_MAX_LEN];
  size_t len = serializeJson(doc, payload, sizeof(payload));
  if (len == 0 || len >= sizeof(payload)) {
    Serial.println("[EVENT] payload too large");
    return;
  }

  // ถ้ามี BACKEND_URL -> คิวส่งไป backend (async)
  if (strlen(BACKEND_URL) > 0) {
    if (wifiOk) {
      if (!msgQueuePush(payload, 1)) {
        Serial.println("[EVENT] queue full, falling back to local log");
        appendLocalLog(type, detail.c_str(), pillsRemaining);
      }
    } else {
      // ออฟไลน์ -> เขียน local log พร้อม rate limiting
      appendLocalLog(type, detail.c_str(), pillsRemaining);
    }
  } else {
    // ไม่ตั้งค่า URL -> เขียน local log
    appendLocalLog(type, detail.c_str(), pillsRemaining);
  }
}

// พยายาม sync local events กลับ backend (เรียกเมื่อกลับมาออนไลน์) — ใช้ message queue
void syncLocalEventsToBackend() {
  if (strlen(BACKEND_URL) == 0 || !wifiOk) return;
  File f = LittleFS.open("/local_events.jsonl", "r");
  if (!f) return;

  // อ่านทั้งไฟล์เก็บไว้ก่อน (กันไฟล์หายระหว่างส่ง)
  String allLines;
  while (f.available()) {
    allLines += f.readStringUntil('\n') + "\n";
  }
  f.close();

  if (allLines.length() == 0) return;

  // แปลงเป็น JSON array
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  int pos = 0;
  while (true) {
    int nl = allLines.indexOf('\n', pos);
    if (nl < 0) break;
    String line = allLines.substring(pos, nl);
    pos = nl + 1;
    line.trim();
    if (line.length() == 0) continue;
    JsonDocument evtDoc;
    if (!deserializeJson(evtDoc, line)) {
      arr.add(evtDoc);
    }
  }

  // Serialize to payload
  char payload[MSG_MAX_LEN];
  size_t len = serializeJson(doc, payload, sizeof(payload));
  if (len == 0 || len >= sizeof(payload)) {
    Serial.println("[FS] sync payload too large");
    return;
  }

  // Queue for async send (type 2 = local log sync)
  if (!msgQueuePush(payload, 2)) {
    Serial.println("[FS] sync queue full, will retry later");
  }
}

// ---------------------------------------------------------------- จอ OLED
void updateDisplay() {
  if (!oledOk) return;
  DateTime n = nowTime();
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(2);
  oled.setCursor(0, 0);
  oled.printf("%02d:%02d", n.hour(), n.minute());
  oled.setTextSize(1);
  oled.setCursor(78, 6);
  oled.printf("%02d/%02d", n.day(), n.month());

  oled.setCursor(0, 20);
  oled.printf("Pills left: %u", pillsRemaining);

  oled.setCursor(0, 32);
  switch (state) {
    case ST_IDLE:          oled.println(F("Status: idle"));     break;
    case ST_REMIND:        oled.println(F("TAKE MEDICINE!"));    break;
    case ST_WAIT_RESPONSE: oled.println(F("Waiting... TAKEN?")); break;
    case ST_VERIFY_FACE:   oled.println(F("Scanning face..."));  break;
  }

  oled.setCursor(0, 44);
  if (activeSlot >= 0) {
    oled.printf("Dose: %s", doseSchedule[activeSlot].label);
  } else if (snoozeSlot >= 0) {
    DateTime s((uint32_t)snoozeUntilSec);
    oled.printf("Snooze -> %02d:%02d", s.hour(), s.minute());
  } else {
    oled.printf("OK:%u Miss:%u Snz:%u", takenToday, missedToday, snoozeToday);
  }

  oled.setCursor(0, 56);
#if IR_ENABLED
  oled.printf("IR:%s", irDisabled ? "stuck" : (irPresent ? "person" : "clear"));
  if (irSilenced) oled.print(F("  MUTED"));
#else
  oled.print(F("IR: off"));
#endif
  oled.display();
}

// ---------------------------------------------------------------- เริ่มเตือน
void startReminder(int8_t slot) {
  if (slot < 0 || slot >= doseCount) {
    Serial.printf("[REMIND] invalid slot %d (doseCount=%d)\n", slot, doseCount);
    return;
  }
  activeSlot = slot;
  faceTries = 0;
  lastRemindMs = 0;
  remindStartedMs = millis();
  state = ST_REMIND;
  buzzer(true);
  Serial.printf("[REMIND] มื้อ %s\n", doseSchedule[slot].label);
}

void handleRemind() {
  if (!irSilenced) {
    digitalWrite(PIN_LED, ((millis() / LED_BLINK_MS) % 2) ? HIGH : LOW);
    buzzer(true);
  }

  if (lastRemindMs == 0) {
    DateTime n = nowTime();
    char msg[256];
    char timeBuf[6];
    fmt2(timeBuf, sizeof(timeBuf), n.hour());
    char timeBuf2[6];
    fmt2(timeBuf2, sizeof(timeBuf2), n.minute());
    snprintf(msg, sizeof(msg),
      "💊 ถึงเวลากินยา: %s\nเวลา %s:%s\nกดปุ่ม \"รับยา\" เมื่อกินแล้ว หรือ \"Snooze\" เพื่อเลื่อน %d นาที\nหรือพิมพ์ 'รับยา' / 'snooze' ในแชทนี้",
      doseSchedule[activeSlot].label, timeBuf, timeBuf2, SNOOZE_MINUTES);
    tgSend(msg);
    logEvent("remind", msg);
    lastRemindMs = millis();
  }
  state = ST_WAIT_RESPONSE;
}

void handleResponse() {
  if (!irSilenced) {
    digitalWrite(PIN_LED, ((millis() / LED_BLINK_MS) % 2) ? HIGH : LOW);
    // เตือนซ้ำทุก 3 นาที (เฉพาะตอนยังไม่ปิดเสียงด้วย IR)
    if (millis() - lastRemindMs >= REPEAT_REMIND_MS) {
      DateTime n = nowTime();
      char msg[128];
      char timeBuf[6];
      fmt2(timeBuf, sizeof(timeBuf), n.hour());
      char timeBuf2[6];
      fmt2(timeBuf2, sizeof(timeBuf2), n.minute());
      snprintf(msg, sizeof(msg),
        "⏰ เตือนซ้ำ: ยังไม่ได้กินยา %s (%s:%s)",
        doseSchedule[activeSlot].label, timeBuf, timeBuf2);
      tgSend(msg);
      logEvent("remind_again", msg);
      lastRemindMs = millis();
    }
    buzzer(true);
  }

  if (millis() - remindStartedMs >= RESPONSE_TIMEOUT_MS) {
    markMissed();
    return;
  }

  if (btnEdge(btnTaken))  { handleTakenPressed();  return; }
  if (btnEdge(btnSnooze)) { handleSnoozePressed(); return; }
  tgPoll();
}

// ---------------------------------------------------------------- การตอบสนอง
void handleTakenPressed() {
  if (state != ST_WAIT_RESPONSE && state != ST_VERIFY_FACE) {
    Serial.println("[BTN] กดรับยา แต่ยังไม่มีมื้อที่กำลังเตือน -> เพิกเฉย");
    return;
  }
  buzzer(false);
  digitalWrite(PIN_LED, LOW);
  faceTries = 0;
  lastFaceTryMs = 0;
  state = ST_VERIFY_FACE;
  logEvent("taken_button", "ผู้ใช้กดปุ่มรับยา -> เริ่มสแกนหน้า");
}

void handleSnoozePressed() {
  if (state != ST_WAIT_RESPONSE && state != ST_VERIFY_FACE) return;
  if (activeSlot < 0 || activeSlot >= doseCount) return;
  buzzer(false);
  digitalWrite(PIN_LED, LOW);
  DateTime n = nowTime();
  snoozeSlot = activeSlot;
  snoozeUntilSec = n.unixtime() + (uint32_t)SNOOZE_MINUTES * 60;
  snoozeToday++;
  char msg[128];
  snprintf(msg, sizeof(msg),
    "😴 เลื่อนแจ้งเตือน %s ไปอีก %d นาที", doseSchedule[activeSlot].label, SNOOZE_MINUTES);
  tgSend(msg);
  logEvent("snooze", msg);
  activeSlot = -1;
  state = ST_IDLE;
  irSilenced = false;
  irSilencedMs = 0;
  irRearmMs = 0;
  updateDisplay();
}

// ---------------------------------------------------------------- สแกนหน้า
bool requestFaceVerify() {
  if (!FACE_VERIFY_ENABLED) return true;
  if (strlen(CAM_NODE_URL) == 0) {
    Serial.println("[FACE] ยังไม่ได้ตั้ง CAM_NODE_URL -> ถือว่าผ่าน (โหมดทดสอบ)");
    return true;
  }
  WiFiClient client;
  HTTPClient http;
  http.setTimeout(7000);
  if (!http.begin(client, String(CAM_NODE_URL))) return false;
  int code = http.GET();
  bool ok = false;
  if (code == 200) {
    String body = http.getString();
    Serial.printf("[FACE] %s\n", body.c_str());
    JsonDocument doc;
    if (!deserializeJson(doc, body)) ok = doc["match"] | false;
  } else {
    Serial.printf("[FACE] HTTP %d\n", code);
  }
  http.end();
  return ok;
}

void handleFaceVerify() {
  if (millis() - lastFaceTryMs < 1200) return;
  lastFaceTryMs = millis();

  if (requestFaceVerify()) {
    markTaken(true);
    return;
  }
  faceTries++;
  if (faceTries >= MAX_FACE_TRIES) {
    char msg[128];
    snprintf(msg, sizeof(msg),
      "⚠️ ยืนยันใบหน้าไม่สำเร็จ %d ครั้ง ผู้สูงอายุอาจต้องได้รับการช่วยเหลือ", MAX_FACE_TRIES);
    tgSend(msg);
    logEvent("face_fail", msg);
    faceTries = 0;
    lastRemindMs = millis();
    if (!irSilenced) buzzer(true);
    state = ST_WAIT_RESPONSE;
  } else {
    tgSend("❌ ใบหน้าไม่ตรง กรุณาลองใหม่");
    char msg[64];
    snprintf(msg, sizeof(msg), "ใบหน้าไม่ตรง ลองใหม่ครั้งที่ %d", faceTries);
    logEvent("face_mismatch", msg);
  }
  updateDisplay();
}

// ---------------------------------------------------------------- บันทึกผล
void markTaken(bool viaFace) {
  buzzer(false);
  digitalWrite(PIN_LED, LOW);
  DateTime n = nowTime();
  if (activeSlot >= 0) doseDone[activeSlot] = true;
  takenToday++;
  if (pillsRemaining > 0) pillsRemaining--;

  char msg[160];
  char timeBuf[6];
  fmt2(timeBuf, sizeof(timeBuf), n.hour());
  char timeBuf2[6];
  fmt2(timeBuf2, sizeof(timeBuf2), n.minute());
  snprintf(msg, sizeof(msg),
    "✅ บันทึกการกินยาแล้ว: %s เวลา %s:%s%s\nยาเหลือ %u เม็ด",
    (activeSlot >= 0 ? doseSchedule[activeSlot].label : "-"),
    timeBuf, timeBuf2,
    viaFace ? " (ยืนยันใบหน้าผ่าน)" : "",
    pillsRemaining);
  tgSend(msg);
  logEvent("taken", msg);

  activeSlot = -1;
  state = ST_IDLE;
  irSilenced = false;
  irSilencedMs = 0;
  irRearmMs = 0;
  checkLowStock();
  updateDisplay();
}

void markMissed() {
  buzzer(false);
  digitalWrite(PIN_LED, LOW);
  if (activeSlot >= 0) doseMissed[activeSlot] = true;
  missedToday++;
  if (pillsRemaining > 0) pillsRemaining--;

  char msg[160];
  snprintf(msg, sizeof(msg),
    "❌ ลืมกินยา: %s\nระบบปิดเสียงเตือนอัตโนมัติแล้ว และตัดยาออก 1 เม็ด",
    (activeSlot >= 0 ? doseSchedule[activeSlot].label : "-"));
  tgSend(msg);
  logEvent("missed", msg);

  activeSlot = -1;
  state = ST_IDLE;
  irSilenced = false;
  irSilencedMs = 0;
  irRearmMs = 0;
  checkLowStock();
  updateDisplay();
}

// ---------------------------------------------------------------- น้ำหนักยา / แจ้งเตือนคลังยา
void updatePillsFromScale() {
  if (!scaleOk || LOADCELL_CALIBRATION == 0.0f) return;
  if (!scale.is_ready()) return;
  float grams = scale.get_units(3);
  int n = (int)lroundf((grams - EMPTY_TRAY_WEIGHT_G) / PILL_WEIGHT_G);
  if (n < 0) n = 0;
  if (n != (int)pillsRemaining) {
    Serial.printf("[SCALE] %.1f g -> %d เม็ด (เดิม %u)\n", grams, n, pillsRemaining);
    pillsRemaining = (uint16_t)n;
  }
}

void checkLowStock() {
  if (pillsRemaining > LOW_STOCK_PILLS || lowStockWarned) return;
  lowStockWarned = true;
  String msg = "📦 ยาใกล้หมด! เหลือ " + String(pillsRemaining) + " เม็ด กรุณาเติมยา";
  tgSend(msg);
  logEvent("low_stock", msg);
}

void checkBattery() {
#if ENABLE_BATTERY_CHECK
  if (batteryWarned) return;
  int raw = analogRead(BATTERY_ADC_PIN);
  float v = (raw * 3.3f / 1023.0f) * BATTERY_DIVIDER;
  if (v < BATTERY_LOW_VOLT) {
    batteryWarned = true;
    String msg = "🔋 แบตเตอรี่ต่ำ (" + String(v, 2) + " V) กรุณาชาร์จ";
    tgSend(msg);
    logEvent("low_battery", msg);
  }
#endif
}

// ---------------------------------------------------------------- สรุปรายวัน
void dailySummary() {
  String msg = "📊 สรุปรายวัน\n";
  msg += "กินยาตรงเวลา: " + String(takenToday) + " ครั้ง\n";
  msg += "ลืมกินยา: " + String(missedToday) + " ครั้ง\n";
  msg += "เลื่อนเตือน: " + String(snoozeToday) + " ครั้ง\n";
  msg += "ยาเหลือ: " + String(pillsRemaining) + " เม็ด";
  tgSend(msg);
  logEvent("daily_summary", msg);
  summarySent = true;
}

// ---------------------------------------------------------------- ตรวจตาราง / snooze
void rolloverIfNeeded(const DateTime &n) {
  int32_t k = dayKeyOf(n);
  if (k == todayKey) return;
  todayKey = k;
  for (uint8_t i = 0; i < doseCount; i++) { doseDone[i] = false; doseMissed[i] = false; }
  takenToday = 0; missedToday = 0; snoozeToday = 0;
  summarySent = false;
  lowStockWarned = false;
  batteryWarned = false;
  Serial.printf("[DAY] ขึ้นวันใหม่ %04d-%02d-%02d\n", n.year(), n.month(), n.day());
}

void checkSchedule(const DateTime &n) {
  uint16_t nowMin = minutesOfDay(n);
  for (uint8_t i = 0; i < doseCount; i++) {
    if (doseDone[i] || doseMissed[i]) continue;
    uint16_t slotMin = (uint16_t)doseSchedule[i].hour * 60 + doseSchedule[i].minute;
    if (nowMin >= slotMin && nowMin < slotMin + DOSE_WINDOW_MIN) {
      startReminder((int8_t)i);
      return;
    }
  }
}

void checkSnooze(const DateTime &n) {
  if (snoozeSlot < 0) return;
  if (n.unixtime() < snoozeUntilSec) return;
  int8_t s = snoozeSlot;
  snoozeSlot = -1;
  if (s >= 0 && s < doseCount) startReminder(s);
}

// ---------------------------------------------------------------- WiFi / เวลา
void connectWifi() {
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.hostname(WIFI_HOSTNAME);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("[WiFi] กำลังเชื่อมต่อ");
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < WIFI_TIMEOUT_MS) {
    delay(300);
    Serial.print('.');
  }
  Serial.println();
  wifiOk = (WiFi.status() == WL_CONNECTED);
  if (wifiOk) {
    Serial.printf("[WiFi] OK  IP=%s  RSSI=%d dBm\n",
                  WiFi.localIP().toString().c_str(), WiFi.RSSI());
    WiFi.setSleepMode(WIFI_MODEM_SLEEP);   // โหมดประหยัดพลังงาน (ยังรับปุ่ม/เสียงได้)
  } else {
    Serial.println("[WiFi] ต่อไม่ติด -> ทำงานแบบ offline (ใช้เวลาจาก RTC)");
  }
}

uint32_t lastNtpSyncMs = 0;
bool     ntpInitialSyncDone = false;   // flag: ซิงค์ครั้งแรกเสร็จแล้ว

// ---------------------------------------------------------------- เวลา: NTP -> RTC (Non-blocking)
// RTC เก็บ "เวลาท้องถิ่น" (UTC+7) เพื่อให้ nowTime() ใช้ง่าย
// เรียกใน setup() เพื่อเริ่ม SNTP แล้วใน loop() จะรอให้ ready เอง (ไม่บล็อก)
void ntpBegin() {
  if (!wifiOk) return;
  configTime(0, 0, NTP_SERVER1, NTP_SERVER2);
  Serial.println("[TIME] SNTP started (non-blocking)");
}

// เรียกใน loop() ทุกครั้ง: ถ้า NTP ready + ยังไม่เคย sync -> sync ครั้งแรก
// หลังจากนั้น ntpResyncTick() จะจัดการ sync ซ้ำทุก NTP_RESYNC_MS
void ntpTick() {
  if (!wifiOk) return;
  time_t t = time(nullptr);
  bool haveNtp = (t >= 1700000000UL);   // epoch >= 2024-01-01
  if (!haveNtp) return;                 // SNTP ยังไม่ ready

  uint32_t nowMs = millis();

  // --- Initial sync (ครั้งแรกหลังบูต) ---
  if (!ntpInitialSyncDone) {
    DateTime local((uint32_t)t + TZ_OFFSET_SEC);
    Serial.printf("[TIME] NTP OK -> %04d-%02d-%02d %02d:%02d:%02d (UTC+7)\n",
                  local.year(), local.month(), local.day(),
                  local.hour(), local.minute(), local.second());
    if (rtcOk) {
      rtc.adjust(local);
      Serial.println("[TIME] เขียนเวลาลง RTC (DS3231) แล้ว");
    }
    lastNtpSyncMs = nowMs;
    ntpInitialSyncDone = true;
    return;
  }

  // --- Periodic resync (เหมือนเดิม) ---
  bool due    = (nowMs - lastNtpSyncMs >= NTP_RESYNC_MS);
  bool rtcBad = (rtcOk && !rtcTimeValid(rtc.now()));
  if (!due && !rtcBad) return;

  if (rtcOk) {
    DateTime l((uint32_t)t + TZ_OFFSET_SEC);
    rtc.adjust(l);
    Serial.printf("[TIME] resync NTP -> RTC %04d-%02d-%02d %02d:%02d:%02d\n",
                  l.year(), l.month(), l.day(), l.hour(), l.minute(), l.second());
    if (rtcBad) logEvent("time_fixed", "ตั้งเวลา RTC จาก NTP สำเร็จ");
  }
  lastNtpSyncMs = nowMs;
}

// ---------------------------------------------------------------- setup
void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println();
  Serial.println(F("===== MedBox boot ====="));

  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, LOW);
  pinMode(PIN_BUZZER, OUTPUT);
  buzzer(false);          // เคารพ BUZZER_ACTIVE_LOW (LOW-trigger ต้องขับ HIGH)
  btnBegin(btnTaken);
  btnBegin(btnSnooze);
  irBegin();

  // --- I2C + OLED ---
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  Wire.pins(PIN_I2C_SDA, PIN_I2C_SCL);   // ให้ Wire.begin() ที่ library เรียกเองใช้ขาเดียวกัน
  Wire.setClock(100000);
  // periphBegin=false สำคัญ: อย่าให้ library ไปเรียก Wire.begin() ทับขาที่ตั้งไว้
  oledOk = oled.begin(SSD1306_SWITCHCAPVCC, 0x3C, false, false);
  if (!oledOk) oledOk = oled.begin(SSD1306_SWITCHCAPVCC, 0x3D, false, false);
  if (oledOk) {
    oled.clearDisplay();
    oled.setTextColor(SSD1306_WHITE);
    oled.setCursor(0, 0);
    oled.println(F("MedBox starting..."));
    oled.display();
    Serial.println("[OLED] OK");
  } else {
    Serial.println("[OLED] ไม่พบ (0x3C/0x3D) - ทำงานต่อโดยไม่มีจอ");
  }

  // --- RTC ---
  rtcOk = rtc.begin(&Wire);
  if (rtcOk) {
    if (rtc.lostPower()) Serial.println("[RTC] lostPower -> ต้อง sync NTP");
    DateTime n = rtc.now();
    Serial.printf("[RTC] OK %04d-%02d-%02d %02d:%02d:%02d\n",
                  n.year(), n.month(), n.day(), n.hour(), n.minute(), n.second());
  } else {
    Serial.println("[RTC] ไม่พบ - ใช้เวลา NTP อย่างเดียว");
  }

  // --- Load cell ---
  scale.begin(PIN_HX711_DT, PIN_HX711_SCK);
  uint32_t t0 = millis();
  while (!scale.is_ready() && millis() - t0 < 2000) delay(20);
  scaleOk = scale.is_ready();
  if (scaleOk) {
    if (LOADCELL_CALIBRATION != 0.0f) {
      scale.set_scale(LOADCELL_CALIBRATION);
      Serial.printf("[HX711] OK (cal=%.2f)\n", LOADCELL_CALIBRATION);
    } else {
      Serial.println("[HX711] OK แต่ยังไม่คาลิเบรต -> ใช้จำนวนยาคงที่");
    }
  } else {
    Serial.println("[HX711] ไม่พร้อม - ข้ามการชั่งน้ำหนัก");
  }

  // --- LittleFS (local log fallback) ---
  if (LittleFS.begin()) {
    Serial.println("[FS] LittleFS OK");
  } else {
    Serial.println("[FS] LittleFS mount failed - local log disabled");
  }

  // --- เครือข่าย + เวลา ---
  connectWifi();
  ntpBegin();   // เริ่ม SNTP แบบ non-blocking (sync จริงจะเกิดใน loop)

  // --- ตรวจว่าเวลาที่จะใช้จริงถูกต้อง (กรณีเปลี่ยนถ่าน RTC ใหม่ / ยังไม่เคยตั้ง) ---
  DateTime t = nowTime();
  if (!rtcTimeValid(t)) {
    Serial.printf("[TIME] เวลายังไม่ถูก (%04d-%02d-%02d) -> NTP ยังไม่สำเร็จ\n",
                  t.year(), t.month(), t.day());
    Serial.println("[TIME] ถ้าต้องการให้ตรงทันที: ต่อ WiFi ให้ติดแล้วรีสตาร์ท หรือตั้งผ่าน Telegram");
    if (wifiOk) {
      tgSend("⚠️ MedBox: เวลายังไม่ถูกต้อง (RTC เพิ่งรีเซ็ต) กำลังพยายามซิงค์ NTP ใหม่");
      logEvent("time_invalid", "เวลายังไม่ถูกต้อง รอ NTP");
    }
  } else {
    Serial.printf("[TIME] เวลาที่ใช้: %04d-%02d-%02d %02d:%02d:%02d\n",
                  t.year(), t.month(), t.day(), t.hour(), t.minute(), t.second());
  }

  // --- ตารางยา: เริ่มด้วยค่าในเครื่องก่อน แล้วดึงจากเซิร์ฟเวอร์ทับถ้าออนไลน์ ---
  applyDefaultSchedule();
  if (wifiOk) fetchSchedule(false);

  // --- เริ่มต้นสถานะวันนี้ ---
  DateTime n = nowTime();
  rolloverIfNeeded(n);
  updatePillsFromScale();
  updateDisplay();

  String bootMsg = "🔌 กล่องยาเริ่มทำงานแล้ว (MedBox online)";
  bootMsg += "\nเวลา " + two(n.hour()) + ":" + two(n.minute()) + " " + String(n.day()) + "/" + String(n.month());
  if (!rtcTimeValid(n)) bootMsg += "\n⚠️ เวลายังไม่ถูก (รอ NTP)";
  if (wifiOk) tgSend(bootMsg);
  logEvent("boot", "อุปกรณ์เริ่มทำงาน");
  Serial.printf("[BOOT] reset reason: %s\n", ESP.getResetReason().c_str());
  Serial.printf("[READY] heap=%u B\n", ESP.getFreeHeap());
}

// ---------------------------------------------------------------- loop
void loop() {
  static bool loopStartedOnce = false;
  if (!loopStartedOnce) { loopStartedOnce = true; Serial.println("[LOOP] loop() started"); }

  // IR sensor: ตรวจถี่ ๆ เพื่อปิดเสียงให้ทันทีเมื่อมีคนมา
  handleIr();

  // ปุ่ม: ตรวจถี่ ๆ เพื่อไม่ให้พลาดการกดสั้น
  if (btnEdge(btnTaken))  handleTakenPressed();
  if (btnEdge(btnSnooze)) handleSnoozePressed();

  // LED กระพริบตอนกำลังเตือน (ยกเว้นตอนปิดเสียงด้วย IR)
  if ((state == ST_REMIND || state == ST_WAIT_RESPONSE) && !irSilenced) {
    digitalWrite(PIN_LED, ((millis() / LED_BLINK_MS) % 2) ? HIGH : LOW);
  }

  uint32_t nowMs = millis();
  if (nowMs - lastCheckMs >= 1000) {
    lastCheckMs = nowMs;
    DateTime n = nowTime();
    rolloverIfNeeded(n);

    bool wifiWasOk = wifiOk;
    wifiOk = (WiFi.status() == WL_CONNECTED);

    // WiFi reconnected -> sync local events to backend
    if (wifiOk && !wifiWasOk) {
      Serial.println("[WiFi] reconnected -> syncing local events");
      syncLocalEventsToBackend();
    }

    updatePillsFromScale();

    // ซิงค์ NTP (ครั้งแรก + ซ้ำเป็นระยะ) แบบ non-blocking
    ntpTick();
    updateTimeValidity();

    // ประมวลผลคิวข้อความ HTTP (async, non-blocking)
    msgQueueTick();

    // ดึงตารางยาจากเซิร์ฟเวอร์ซ้ำทุก 10 นาที (แก้ตารางจากเว็บแล้วไม่ต้องแฟลชใหม่)
    if (wifiOk) scheduleTick();

    switch (state) {
      case ST_IDLE:
        if (snoozeSlot >= 0) checkSnooze(n);
        // ตรวจตารางยาเฉพาะตอนเวลาถูกต้องแล้ว (กัน trigger ผิดเวลา)
        if (state == ST_IDLE && timeValid) checkSchedule(n);
        if (state == ST_IDLE && timeValid) {
          checkBattery();
          checkLowStock();
          if (n.hour() == DAILY_SUMMARY_HOUR && n.minute() == 0 && !summarySent) dailySummary();
          if (wifiOk) tgPoll();
        }
        break;
      case ST_REMIND:        handleRemind();      break;
      case ST_WAIT_RESPONSE: handleResponse();    break;
      case ST_VERIFY_FACE:   handleFaceVerify();  break;
    }
  }

  if (nowMs - lastOledMs >= 1000) {
    lastOledMs = nowMs;
    updateDisplay();
  }

#if DEEP_SLEEP_ENABLED
  // ต้องต่อ GPIO16 (D0) เข้ากับ RST เพื่อให้ตื่นได้
  static uint32_t idleSince = 0;
  if (state == ST_IDLE && snoozeSlot < 0) {
    if (idleSince == 0) idleSince = millis();
    if (millis() - idleSince > IDLE_CHECK_MS) {
      Serial.println(F("[SLEEP] deep sleep"));
      delay(50);
      ESP.deepSleep((uint64_t)IDLE_CHECK_MS * 1000ULL, WAKE_RF_DEFAULT);
    }
  } else {
    idleSince = 0;
  }
#endif

  delay(5);
}





