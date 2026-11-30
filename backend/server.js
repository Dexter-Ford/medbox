#!/usr/bin/env node
/**
 * backend/server.js — API + หน้าเว็บสรุปของกล่องยา
 * ใช้ Node.js ล้วน ไม่ต้อง npm install
 *
 *   node backend/server.js           # เริ่มที่พอร์ต 3000
 *   PORT=8080 node backend/server.js
 *
 * Endpoint:
 *   POST /api/events        ESP8266 ส่ง log (JSON) เข้ามาเก็บ
 *   GET  /api/events?limit= ดู log ล่าสุด
 *   GET  /api/state?date=   สรุปของวัน (YYYY-MM-DD, ค่าเริ่มต้น = วันนี้)
 *   GET  /api/report?from=&to=  สรุปรายวันหลายวัน + ความสม่ำเสมอ (ค่าเริ่มต้น 7 วันล่าสุด)
 *   GET  /api/report.csv?from=&to=  รายงานเดียวกันในรูปแบบ CSV (เปิด Excel)
 *   GET  /report            หน้ารายงานย้อนหลัง (เลือกช่วงวันที่ได้)
 *   GET  /api/schedule      ตารางยาที่บันทึกไว้ (เฟิร์มแวร์ดึงไปใช้เอง) / POST = บันทึกใหม่
 *   POST /api/schedule/reset คืนตารางยาเป็นค่าเริ่มต้น
 *   GET  /schedule          หน้าเว็บแก้ตารางยา (ไม่ต้องแฟลชเฟิร์มแวร์ใหม่)
 *   POST /api/face/verify   ESP32-CAM ส่งภาพ JPEG -> ตอบ {match:true|false} (LBPH)
 *   POST /api/face/enroll?name=  ลงทะเบียนใบหน้า (body = ภาพ JPEG ของผู้สูงอายุ)
 *   GET  /api/face/enrolled รายชื่อคนที่ลงทะเบียนไว้
 *   GET  /                  หน้าเว็บสรุป (auto refresh)
 *
 * ★ ระบบรู้จำใบหน้า: เรียก scripts/face_recog.py (OpenCV LBPH) ผ่าน child_process
 *   ถ้าติดตั้ง OpenCV ไว้ = ทำงานจริง; ถ้าไม่ = ตอบ 501 พร้อมเหตุผล (ไม่แกล้งผ่าน)
 *   ตั้งค่าได้ด้วย env: FACE_THRESHOLD (ค่าเริ่มต้น 70), FACE_PYTHON, FACE_SCRIPT
 *   FACE_VERDICT=allow|deny ยังใช้เป็นโหมดจำลองไว้ซ้อมมือได้
 */
'use strict';

const http = require('http');
const fs = require('fs').promises;
const fssync = require('fs');  // for sync operations where needed
const path = require('path');
const url = require('url');
const { execFile } = require('child_process');

const PORT = Number(process.env.PORT || 3000);
// ไฟล์ข้อมูล (เปลี่ยนได้ด้วย env DATA_DIR — ใช้ในเทสต์เพื่อไม่ให้ปนข้อมูลจริง)
const DATA_DIR = process.env.DATA_DIR
  ? path.resolve(process.env.DATA_DIR)
  : path.join(__dirname, 'data');
const EVENTS_FILE = path.join(DATA_DIR, 'events.jsonl');
const FACES_DIR = path.join(DATA_DIR, 'faces');
const FACE_ENROLL_DIR = path.join(FACES_DIR, 'enrolled');

const FACE_VERDICT = process.env.FACE_VERDICT || ''; // '' = ใช้ตัวรู้จำจริง, 'allow' | 'deny' = โหมดจำลอง
const FACE_SCRIPT = process.env.FACE_SCRIPT
  ? path.resolve(process.env.FACE_SCRIPT)
  : path.join(__dirname, '..', 'scripts', 'face_recog.py');
const FACE_PYTHON = process.env.FACE_PYTHON || 'python3';
const FACE_THRESHOLD = Number(process.env.FACE_THRESHOLD || 70);
const FACE_TIMEOUT_MS = Number(process.env.FACE_TIMEOUT_MS || 10000);  // reduced from 20s

// ตารางยา (เก็บเป็นไฟล์ JSON — เฟิร์มแวร์ดึงไปใช้เองตอนบูต/ทุก 10 นาที)
const SCHEDULE_FILE = path.join(DATA_DIR, 'schedule.json');
const DOSE_MAX = 8;          // จำนวนมื้อสูงสุด (ตรงกับ DOSE_MAX ใน config.h)
const LABEL_MAX = 19;        // label ต้องสั้นพอแสดงบน OLED 128px (ASCII)
const DEFAULT_SCHEDULE = [
  { hour: 8, minute: 0, label: 'Morning 08:00' },
  { hour: 12, minute: 0, label: 'Noon 12:00' },
  { hour: 18, minute: 0, label: 'Evening 18:00' },
];

// CORS: restrict to known origins in production
const ALLOWED_ORIGINS = (process.env.ALLOWED_ORIGINS || '*').split(',').map(s => s.trim());

// LBPH Model Cache
let lbphCache = { recognizer: null, labels: null, names: null, mtime: 0 };

// Log rotation settings
const MAX_EVENT_LINES = 10000;
const ROTATE_CHECK_INTERVAL = 100;  // check every N events

let eventWriteCount = 0;

async function ensureDirs() {
  await fs.mkdir(DATA_DIR, { recursive: true });
  await fs.mkdir(FACES_DIR, { recursive: true });
  await fs.mkdir(FACE_ENROLL_DIR, { recursive: true });
}

// Initialize directories
(async () => { await ensureDirs(); })();

// ---------------------------------------------------------------- helpers
function readBody(req, limitBytes = 4 * 1024 * 1024) {
  return new Promise((resolve, reject) => {
    const chunks = [];
    let size = 0;
    req.on('data', (c) => {
      size += c.length;
      if (size > limitBytes) {
        reject(new Error('payload too large'));
        req.destroy();
        return;
      }
      chunks.push(c);
    });
    req.on('end', () => resolve(Buffer.concat(chunks)));
    req.on('error', reject);
  });
}

function sendJson(res, code, obj, reqOrigin) {
  const body = JSON.stringify(obj);
  let origin = '*';
  if (reqOrigin && (ALLOWED_ORIGINS.includes('*') || ALLOWED_ORIGINS.includes(reqOrigin))) {
    origin = reqOrigin;
  }
  const headers = {
    'Content-Type': 'application/json; charset=utf-8',
    'Access-Control-Allow-Methods': 'GET, POST, OPTIONS',
    'Access-Control-Allow-Headers': 'Content-Type',
    'Content-Length': Buffer.byteLength(body),
  };
  if (origin) {
    headers['Access-Control-Allow-Origin'] = origin;
  }
  res.writeHead(code, headers);
  res.end(body);
}

function todayStr() {
  const d = new Date();
  const p = (n) => String(n).padStart(2, '0');
  return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())}`;
}

// ---------------------------------------------------------------- ตารางยา
/** อ่านตารางยาที่บันทึกไว้ (ไม่มีไฟล์ = ใช้ค่าเริ่มต้น) */
async function readSchedule() {
  let saved = null;
  try {
    const data = await fs.readFile(SCHEDULE_FILE, 'utf8');
    saved = JSON.parse(data);
  } catch {
    saved = null;
  }
  const list = saved && Array.isArray(saved.schedule) && saved.schedule.length
    ? saved.schedule
    : DEFAULT_SCHEDULE;
  return {
    schedule: list.map((d) => ({
      hour: Number(d.hour),
      minute: Number(d.minute),
      label: String(d.label || `Dose ${pad2(d.hour)}:${pad2(d.minute)}`),
    })),
    source: saved && saved.schedule ? 'saved' : 'default',
    updatedAt: (saved && saved.updatedAt) || null,
  };
}

function pad2(n) {
  return String(n).padStart(2, '0');
}

/** ตรวจ/ทำความสะอาดตารางยาที่รับมา -> { ok, schedule } หรือ { ok:false, error } */
function normalizeSchedule(input) {
  if (!Array.isArray(input) || input.length === 0) {
    return { ok: false, error: 'ต้องมีอย่างน้อย 1 มื้อ (สูงสุด ' + DOSE_MAX + ' มื้อ)' };
  }
  if (input.length > DOSE_MAX) {
    return { ok: false, error: `มื้อได้สูงสุด ${DOSE_MAX} มื้อ (ส่งมา ${input.length})` };
  }
  const out = [];
  const seen = new Set();
  for (const raw of input) {
    const hour = Number(raw && raw.hour);
    const minute = Number(raw && raw.minute);
    if (!Number.isInteger(hour) || hour < 0 || hour > 23) {
      return { ok: false, error: 'ชั่วโมงต้องเป็นจำนวนเต็ม 0-23' };
    }
    if (!Number.isInteger(minute) || minute < 0 || minute > 59) {
      return { ok: false, error: 'นาทีต้องเป็นจำนวนเต็ม 0-59' };
    }
    const key = `${pad2(hour)}:${pad2(minute)}`;
    if (seen.has(key)) return { ok: false, error: `เวลาซ้ำกัน: ${key}` };
    seen.add(key);
    // label: ตัดอักขระควบคุม, จำกัดความยาว (OLED แสดงได้เฉพาะ ASCII)
    const label =
      String((raw && raw.label) || '')
        .replace(/[\u0000-\u001f\u007f]/g, '')
        .trim()
        .slice(0, LABEL_MAX) || `Dose ${key}`;
    out.push({ hour, minute, label });
  }
  out.sort((a, b) => a.hour * 60 + a.minute - (b.hour * 60 + b.minute));
  return { ok: true, schedule: out };
}

async function saveSchedule(schedule) {
  const payload = { schedule, updatedAt: new Date().toISOString() };
  await fs.writeFile(SCHEDULE_FILE, JSON.stringify(payload, null, 2) + '\n');
  return payload;
}

/** มื้อถัดไปของวันนี้ (ใช้แสดงบนหน้าเว็บ) */
function nextDose(schedule, now = new Date()) {
  const nowMin = now.getHours() * 60 + now.getMinutes();
  const up = schedule
    .map((d) => ({ ...d, min: d.hour * 60 + d.minute }))
    .filter((d) => d.min > nowMin)
    .sort((a, b) => a.min - b.min)[0];
  if (!up) return null;
  return { time: `${pad2(up.hour)}:${pad2(up.minute)}`, label: up.label, inMinutes: up.min - nowMin };
}

// ---------------------------------------------------------------- รู้จำใบหน้า
/** เรียก scripts/face_recog.py แล้วคืน JSON ที่สคริปต์พิมพ์ออกมา (ไม่ throw) */
function runRecognizer(args) {
  return new Promise((resolve) => {
    const argv = [...args, '--dir', FACES_DIR, '--threshold', String(FACE_THRESHOLD)];
    execFile(
      FACE_PYTHON,
      [FACE_SCRIPT, ...argv],
      { timeout: FACE_TIMEOUT_MS, maxBuffer: 1024 * 1024 },
      (err, stdout, stderr) => {
        const text = String(stdout || '').trim();
        const line = text.split('\n').filter(Boolean).pop();
        if (line) {
          try {
            return resolve(JSON.parse(line));
          } catch {
            /* ตกไปรายงาน error ข้างล่าง */
          }
        }
        const detail = String(stderr || '').trim() || (err && err.message) || 'ไม่ทราบสาเหตุ';
        resolve({ ok: false, error: detail.split('\n').pop().slice(0, 300) });
      }
    );
  });
}

/** รายชื่อคนที่ลงทะเบียนไว้ (อ่านจากโฟลเดอร์ enrolled) */
async function enrolledPeople() {
  try {
    const entries = await fs.readdir(FACE_ENROLL_DIR, { withFileTypes: true });
    const exts = ['.pgm', '.jpg', '.jpeg', '.png'];
    const people = [];
    for (const entry of entries) {
      if (!entry.isDirectory()) continue;
      const personDir = path.join(FACE_ENROLL_DIR, entry.name);
      const files = await fs.readdir(personDir);
      const samples = files.filter((f) => exts.includes(path.extname(f).toLowerCase())).length;
      if (samples > 0) {
        people.push({ name: entry.name, samples });
      }
    }
    return people;
  } catch {
    return [];
  }
}

async function loadEvents() {
  try {
    const data = await fs.readFile(EVENTS_FILE, 'utf8');
    return data
      .split('\n')
      .filter(Boolean)
      .map((line) => {
        try {
          return JSON.parse(line);
        } catch {
          return null;
        }
      })
      .filter(Boolean);
  } catch {
    return [];
  }
}

// Log rotation: keep only last MAX_EVENT_LINES
async function rotateEventsIfNeeded() {
  eventWriteCount++;
  if (eventWriteCount % ROTATE_CHECK_INTERVAL !== 0) return;
  try {
    const data = await fs.readFile(EVENTS_FILE, 'utf8');
    const lines = data.split('\n').filter(Boolean);
    if (lines.length > MAX_EVENT_LINES) {
      const keep = lines.slice(-MAX_EVENT_LINES);
      await fs.writeFile(EVENTS_FILE, keep.join('\n') + '\n');
      console.log(`[events] rotated: kept last ${MAX_EVENT_LINES} lines`);
    }
  } catch {
    // file doesn't exist or other error, ignore
  }
}

function summarize(events, date) {
  const dayEvents = events.filter((e) => (e.time || '').startsWith(date));
  const count = (t) => dayEvents.filter((e) => e.type === t).length;
  const last = dayEvents[dayEvents.length - 1];
  return {
    date,
    taken: count('taken'),
    missed: count('missed'),
    snooze: count('snooze'),
    remind: count('remind') + count('remind_again'),
    faceFail: count('face_fail') + count('face_mismatch'),
    irPresent: count('ir_present'),
    pillsLeft: last && typeof last.pills === 'number' ? last.pills : null,
    events: dayEvents.length,
    lastEventAt: last ? last.time : null,
  };
}

// ชื่อเหตุการณ์เป็นภาษาไทยสำหรับแสดงบนหน้าเว็บ
const TYPE_LABEL = {
  remind: 'แจ้งเตือนกินยา',
  remind_again: 'เตือนซ้ำ',
  ir_present: 'ตรวจพบคนหน้ากล่อง',
  ir_absent: 'ไม่มีคนหน้ากล่อง',
  ir_stuck: 'เซนเซอร์ IR ผิดปกติ (ค่าค้าง)',
  ir_ok: 'เซนเซอร์ IR กลับมาปกติ',
  taken: 'กินยาแล้ว',
  taken_button: 'กดปุ่มรับยา (เริ่มสแกนหน้า)',
  missed: 'ลืมกินยา',
  snooze: 'เลื่อนเตือน',
  face_fail: 'ยืนยันหน้าไม่ผ่าน',
  face_mismatch: 'ใบหน้าไม่ตรง',
  low_stock: 'ยาใกล้หมด',
  low_battery: 'แบตเตอรี่ต่ำ',
  daily_summary: 'สรุปรายวัน',
  time_invalid: 'เวลายังไม่ถูกต้อง',
  time_fixed: 'ซิงค์เวลาสำเร็จ',
  boot: 'เริ่มทำงาน',
};

function typeLabel(t) {
  return TYPE_LABEL[t] || t || '';
}

// ---------------------------------------------------------------- รายงานย้อนหลัง
function fmtDate(d) {
  const p = (n) => String(n).padStart(2, '0');
  return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())}`;
}

function parseDate(str) {
  const m = /^(\d{4})-(\d{2})-(\d{2})$/.exec(String(str || ''));
  if (!m) return null;
  return new Date(Number(m[1]), Number(m[2]) - 1, Number(m[3]));
}

/** รายชื่อวันที่จาก from ถึง to (จำกัด 400 วัน กันลูปยาว) */
function dateList(fromStr, toStr) {
  const from = parseDate(fromStr);
  const to = parseDate(toStr);
  if (!from || !to || from > to) return [];
  const out = [];
  for (let d = new Date(from); d <= to && out.length < 400; d.setDate(d.getDate() + 1)) {
    out.push(fmtDate(d));
  }
  return out;
}

/** สรุปรายวันในช่วงวันที่ (ใช้ summarize() ตัวเดิมต่อวัน) */
function reportFor(events, fromStr, toStr) {
  const days = dateList(fromStr, toStr).map((date) => {
    const s = summarize(events, date);
    return {
      date,
      taken: s.taken,
      missed: s.missed,
      snooze: s.snooze,
      remind: s.remind,
      faceFail: s.faceFail,
      irPresent: s.irPresent,
      pillsLeft: s.pillsLeft,
      events: s.events,
    };
  });
  const totals = {
    taken: 0, missed: 0, snooze: 0, remind: 0, faceFail: 0, irPresent: 0, events: 0,
  };
  for (const day of days) for (const key of Object.keys(totals)) totals[key] += day[key];
  const doses = totals.taken + totals.missed;
  const adherence = doses ? Math.round((totals.taken / doses) * 100) : null;
  return { from: fromStr, to: toStr, days, totals, adherence };
}

// ---------------------------------------------------------------- pages
function dashboardHtml(state, recent) {
  const rows = recent
    .slice()
    .reverse()
    .map(
      (e) =>
        `<tr><td>${e.time || ''}</td><td>${typeLabel(e.type)}</td><td>${(e.detail || '')
          .toString()
          .replace(/</g, '&lt;')}</td><td>${e.pills ?? ''}</td></tr>`
    )
    .join('');

  return `<!doctype html>
<html lang="th"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="refresh" content="30">
<title>MedBox - ${state.date}</title>
<style>
  body{font-family:system-ui,-apple-system,"Segoe UI",sans-serif;background:#0f172a;color:#e2e8f0;margin:0;padding:24px}
  h1{font-size:20px;margin:0 0 16px}
  .cards{display:flex;gap:12px;flex-wrap:wrap;margin-bottom:24px}
  .card{background:#1e293b;border-radius:12px;padding:16px 20px;min-width:120px}
  .card b{display:block;font-size:26px;margin-top:4px}
  .ok b{color:#4ade80}.bad b{color:#f87171}.warn b{color:#fbbf24}
  table{width:100%;border-collapse:collapse;background:#1e293b;border-radius:12px;overflow:hidden;font-size:14px}
  th,td{padding:8px 12px;text-align:left;border-bottom:1px solid #334155}
  th{background:#273449;font-weight:600}
  a{color:#60a5fa}
  .muted{color:#94a3b8;font-size:13px}
</style></head>
<body>
<h1>กล่องยา - ข้อมูลวันที่ ${state.date}</h1>
<div class="cards">
  <div class="card ok"><span>กินยาแล้ว</span><b>${state.taken}</b></div>
  <div class="card bad"><span>ลืมกิน</span><b>${state.missed}</b></div>
  <div class="card warn"><span>เลื่อนเตือน</span><b>${state.snooze}</b></div>
  <div class="card warn"><span>ยืนยันหน้าไม่ผ่าน</span><b>${state.faceFail}</b></div>
  <div class="card"><span>มีคนมาหน้ากล่อง</span><b>${state.irPresent}</b></div>
  <div class="card"><span>ยาเหลือ (เม็ด)</span><b>${state.pillsLeft ?? '-'}</b></div>
</div>
<table><thead><tr><th>เวลา</th><th>เหตุการณ์</th><th>รายละเอียด</th><th>ยาเหลือ</th></tr></thead>
<tbody>${rows || '<tr><td colspan="4">ยังไม่มีข้อมูล</td></tr>'}</tbody></table>
<p class="muted">อัปเดตอัตโนมัติทุก 30 วินาที · API: <a href="/api/state">/api/state</a> ·
<a href="/api/events?limit=50">/api/events</a> · <a href="/enroll">ลงทะเบียนใบหน้า</a> ·
<a href="/report">รายงานย้อนหลัง</a> · <a href="/schedule">ตารางยา</a></p>
</body></html>`;
}

/**
 * หน้าลงทะเบียน/ทดสอบใบหน้าผ่านเบราว์เซอร์ (ไม่ต้องใช้ curl)
 * ใช้ getUserMedia บน localhost หรือช่อง "เลือกไฟล์/ถ่ายรูป" บนมือถือ (http บน LAN กล้องจะถูกบล็อก)
 */
function enrollHtml(people, threshold) {
  const list = people.length
    ? `<ul>${people
        .map((p) => `<li><b>${p.name.replace(/</g, '&lt;')}</b> — ${p.samples} รูป</li>`)
        .join('')}</ul>`
    : '<p class="muted">ยังไม่มีใครลงทะเบียน</p>';

  return `<!doctype html>
<html lang="th"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ลงทะเบียนใบหน้า - MedBox</title>
<style>
  body{font-family:system-ui,-apple-system,"Segoe UI",sans-serif;background:#0f172a;color:#e2e8f0;margin:0;padding:24px}
  h1{font-size:20px;margin:0 0 4px}h2{font-size:15px;margin:18px 0 8px;color:#cbd5e1}
  .grid{display:flex;gap:16px;flex-wrap:wrap;margin-top:16px}
  .box{background:#1e293b;border-radius:12px;padding:16px;flex:1 1 320px;min-width:300px}
  video{width:100%;max-width:360px;border-radius:10px;background:#0b1220;margin-top:10px;transform:scaleX(-1)}
  label{display:block;margin:8px 0;font-size:14px}
  input[type=text],input:not([type]){width:100%;padding:8px;border-radius:8px;border:1px solid #334155;background:#0b1220;color:#e2e8f0}
  input[type=file]{color:#cbd5e1;font-size:13px}
  button{background:#2563eb;color:#fff;border:0;border-radius:8px;padding:10px 14px;font-size:14px;cursor:pointer;margin:6px 6px 0 0}
  button:disabled{background:#475569;cursor:not-allowed}
  pre{background:#0b1220;border-radius:8px;padding:10px;font-size:12px;white-space:pre-wrap;word-break:break-all}
  a{color:#60a5fa}.muted{color:#94a3b8;font-size:13px}
</style></head>
<body>
<h1>ลงทะเบียนใบหน้า</h1>
<p class="muted">เกณฑ์ผ่าน: ระยะ LBPH ≤ ${threshold} · แนะนำ 2–3 รูปต่อคน (หน้าตรง แสงพอ ไม่สวม mask)</p>
<div class="grid">
  <div class="box">
    <label>ชื่อ <input id="name" placeholder="เช่น ยายสมศรี" autocomplete="off"></label>
    <button id="camBtn">เปิดกล้อง</button>
    <button id="shotBtn" disabled>ถ่าย + ลงทะเบียน</button>
    <video id="v" playsinline autoplay muted></video>
    <p class="muted">กล้องในเบราว์เซอร์ใช้ได้เมื่อเปิดผ่าน <code>localhost</code> —
      จากมือถือให้ใช้ช่อง "เลือกไฟล์/ถ่ายรูป" ด้านล่างแทน</p>
    <label>หรือเลือกไฟล์/ถ่ายจากมือถือ <input id="file" type="file" accept="image/*" capture="user"></label>
  </div>
  <div class="box">
    <h2>ทดสอบสแกน (ภาพจะถูกบันทึกไว้ด้วย)</h2>
    <button id="testBtn">ถ่ายแล้วตรวจว่าใช่คนที่ลงทะเบียนไหม</button>
    <pre id="out">—</pre>
    <h2>ลงทะเบียนแล้ว (${people.length} คน)</h2>
    ${list}
  </div>
</div>
<p class="muted">กลับไป <a href="/">หน้า dashboard</a> · ข้อมูล: <a href="/api/face/enrolled">/api/face/enrolled</a></p>
<script>
const $ = (id) => document.getElementById(id);
let stream = null;
function show(obj) { $('out').textContent = typeof obj === 'string' ? obj : JSON.stringify(obj, null, 2); }
async function send(url, body) {
  const res = await fetch(url, { method: 'POST', headers: { 'Content-Type': 'image/jpeg' }, body: body });
  let data = { error: 'invalid response' };
  try { data = await res.json(); } catch (e) { /* ไม่ใช่ JSON */ }
  return { status: res.status, data: data };
}
function grab() {
  const v = $('v');
  if (!v.videoWidth) return Promise.resolve(null);
  const c = document.createElement('canvas');
  c.width = v.videoWidth; c.height = v.videoHeight;
  c.getContext('2d').drawImage(v, 0, 0);
  return new Promise(function (resolve) { c.toBlob(resolve, 'image/jpeg', 0.92); });
}
function currentName() {
  const n = $('name').value.trim();
  if (!n) show('ใส่ชื่อก่อนลงทะเบียน');
  return n;
}
$('camBtn').onclick = async function () {
  try {
    stream = await navigator.mediaDevices.getUserMedia({ video: { facingMode: 'user' } });
    $('v').srcObject = stream;
    $('shotBtn').disabled = false;
    show('กล้องพร้อม — จัดหน้าให้อยู่กลางภาพ');
  } catch (e) {
    show('เปิดกล้องไม่ได้: ' + e.message + ' — ใช้ช่องเลือกไฟล์แทน');
  }
};
$('shotBtn').onclick = async function () {
  const name = currentName();
  if (!name) return;
  const blob = await grab();
  if (!blob) { show('ยังไม่ได้เปิดกล้อง'); return; }
  const r = await send('/api/face/enroll?name=' + encodeURIComponent(name), blob);
  show({ status: r.status, response: r.data });
  if (r.data && r.data.ok) setTimeout(function () { location.reload(); }, 1200);
};
$('testBtn').onclick = async function () {
  const blob = await grab();
  if (!blob) { show('เปิดกล้องก่อน'); return; }
  const r = await send('/api/face/verify', blob);
  show({ status: r.status, response: r.data });
};
$('file').onchange = async function (ev) {
  const name = currentName();
  const f = ev.target.files && ev.target.files[0];
  if (!f || !name) return;
  const r = await send('/api/face/enroll?name=' + encodeURIComponent(name), f);
  show({ status: r.status, response: r.data });
  if (r.data && r.data.ok) setTimeout(function () { location.reload(); }, 1200);
};
</script>
</body></html>`;
}

/**
 * รายงานย้อนหลังหลายวัน (ใช้ข้อมูลจาก /api/report ตัวเดียวกัน)
 */
function reportHtml(report) {
  const { from, to, days, totals, adherence } = report;
  const dayArray = Array.isArray(days) ? days : [];
  const maxDose = Math.max(1, ...dayArray.map((d) => (d.taken || 0) + (d.missed || 0)));

  const rows = dayArray.length
    ? dayArray
        .map((d) => {
          const okPct = Math.round((d.taken / maxDose) * 100);
          const badPct = Math.round((d.missed / maxDose) * 100);
          return `<tr><td>${d.date}</td><td>${d.taken}</td><td>${d.missed}</td><td>${d.snooze}</td>
            <td>${d.faceFail}</td><td>${d.pillsLeft ?? '-'}</td>
            <td class="bar"><span class="fill-ok" style="width:${okPct}%"></span><span class="fill-bad" style="width:${badPct}%"></span></td></tr>`;
        })
        .join('')
    : '<tr><td colspan="7">ไม่มีข้อมูลในช่วงวันที่นี้ (ตรวจรูปแบบวันที่ YYYY-MM-DD)</td></tr>';

  return `<!doctype html>
<html lang="th"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>รายงานย้อนหลัง - MedBox</title>
<style>
  body{font-family:system-ui,-apple-system,"Segoe UI",sans-serif;background:#0f172a;color:#e2e8f0;margin:0;padding:24px}
  h1{font-size:20px;margin:0 0 12px}
  .cards{display:flex;gap:12px;flex-wrap:wrap;margin:0 0 18px}
  .card{background:#1e293b;border-radius:12px;padding:14px 18px;min-width:120px}
  .card b{display:block;font-size:24px;margin-top:4px}
  .ok b{color:#4ade80}.bad b{color:#f87171}.warn b{color:#fbbf24}
  form{display:flex;gap:10px;flex-wrap:wrap;align-items:end;margin:0 0 18px}
  label{font-size:13px;color:#94a3b8;display:block}
  input,button{padding:8px;border-radius:8px;border:1px solid #334155;background:#0b1220;color:#e2e8f0;font-size:14px}
  button{background:#2563eb;border:0;cursor:pointer}
  table{width:100%;border-collapse:collapse;background:#1e293b;border-radius:12px;overflow:hidden;font-size:14px}
  th,td{padding:8px 12px;text-align:left;border-bottom:1px solid #334155}
  th{background:#273449;font-weight:600}
  td.bar{width:180px}
  .bar{display:flex;height:12px;background:#0b1220;border-radius:6px;overflow:hidden;margin-top:4px}
  .fill-ok{background:#4ade80;display:block;height:100%}
  .fill-bad{background:#f87171;display:block;height:100%}
  a{color:#60a5fa}.muted{color:#94a3b8;font-size:13px}
</style></head>
<body>
<h1>รายงานย้อนหลัง ${from} → ${to}</h1>
<div class="cards">
  <div class="card ok"><span>กินยาครบ</span><b>${totals.taken}</b></div>
  <div class="card bad"><span>ลืมกิน</span><b>${totals.missed}</b></div>
  <div class="card warn"><span>เลื่อนเตือน</span><b>${totals.snooze}</b></div>
  <div class="card"><span>ยืนยันหน้าไม่ผ่าน</span><b>${totals.faceFail}</b></div>
  <div class="card ${adherence !== null && adherence >= 80 ? 'ok' : 'bad'}">
    <span>ความสม่ำเสมอ</span><b>${adherence === null ? '-' : adherence + '%'}</b></div>
</div>
<form method="get" action="/report">
  <div><label for="from">จากวันที่</label><input id="from" type="date" name="from" value="${from}"></div>
  <div><label for="to">ถึงวันที่</label><input id="to" type="date" name="to" value="${to}"></div>
  <button type="submit">ดูรายงาน</button>
</form>
<table><thead><tr><th>วันที่</th><th>กิน</th><th>ลืม</th><th>เลื่อน</th>
  <th>หน้าไม่ผ่าน</th><th>ยาเหลือ</th><th>สัดส่วน (เขียว=กิน / แดง=ลืม)</th></tr></thead>
<tbody>${rows}</tbody></table>
<p class="muted">ข้อมูลจาก <a href="/api/report?from=${from}&to=${to}">/api/report</a> ·
  <a href="/api/report.csv?from=${from}&to=${to}">ดาวน์โหลด CSV</a> ·
  <a href="/">dashboard วันนี้</a> · <a href="/enroll">ลงทะเบียนใบหน้า</a> · <a href="/schedule">ตารางยา</a></p>
</body></html>`;
}

/** CSV ของรายงาน (เปิดใน Excel ได้ — ใส่ BOM ให้ภาษาไทยไม่เพี้ยน) */
function reportCsv(report) {
  const head = ['date', 'taken', 'missed', 'snooze', 'remind', 'faceFail', 'irPresent', 'pillsLeft', 'events'];
  const lines = [head.join(',')];
  for (const d of report.days) {
    lines.push([d.date, d.taken, d.missed, d.snooze, d.remind, d.faceFail, d.irPresent, d.pillsLeft ?? '', d.events].join(','));
  }
  lines.push(['TOTAL', report.totals.taken, report.totals.missed, report.totals.snooze, report.totals.remind, report.totals.faceFail, report.totals.irPresent, '', report.totals.events].join(','));
  lines.push(['ADHERENCE_%', report.adherence === null ? '' : report.adherence].join(','));
  return '\ufeff' + lines.join('\r\n') + '\r\n';
}

function esc(s) {
  return String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
}

/**
 * หน้าปรับตารางยา (บันทึกฝั่งเซิร์ฟเวอร์ -> เฟิร์มแวร์ดึงไปใช้เอง ไม่ต้องแฟลชใหม่)
 */
function scheduleHtml(current, next) {
  const rows = current.schedule
    .map(
      (d) => `<tr>
      <td><input type="time" class="t" value="${pad2(d.hour)}:${pad2(d.minute)}" required></td>
      <td><input type="text" class="l" maxlength="${LABEL_MAX}" value="${esc(d.label)}" placeholder="ชื่อมื้อ (อังกฤษ/ตัวเลข)"></td>
      <td><button type="button" class="del" title="ลบมื้อนี้">✕</button></td>
    </tr>`
    )
    .join('');

  return `<!doctype html>
<html lang="th"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ตารางยา - MedBox</title>
<style>
  body{font-family:system-ui,-apple-system,"Segoe UI",sans-serif;background:#0f172a;color:#e2e8f0;margin:0;padding:24px}
  h1{font-size:20px;margin:0 0 14px}
  .cards{display:flex;gap:12px;flex-wrap:wrap;margin:0 0 18px}
  .card{background:#1e293b;border-radius:12px;padding:14px 18px;min-width:130px}
  .card b{display:block;font-size:22px;margin-top:4px}
  .ok b{color:#4ade80}.warn b{color:#fbbf24}
  table{width:100%;border-collapse:collapse;background:#1e293b;border-radius:12px;overflow:hidden;font-size:14px;margin:0 0 14px}
  th,td{padding:8px 12px;text-align:left;border-bottom:1px solid #334155}
  th{background:#273449;font-weight:600}
  input,button{padding:8px;border-radius:8px;border:1px solid #334155;background:#0b1220;color:#e2e8f0;font-size:14px}
  input.t{width:120px}input.l{width:100%;max-width:280px}
  button{background:#2563eb;border:0;cursor:pointer}
  button.ghost{background:#334155}
  button.del{background:#7f1d1d}
  .row{display:flex;gap:10px;flex-wrap:wrap;align-items:center;margin:0 0 16px}
  #out{white-space:pre-wrap;font-family:ui-monospace,monospace;font-size:13px;background:#0b1220;border:1px solid #334155;border-radius:10px;padding:10px;margin:14px 0 0;min-height:1.5em}
  a{color:#60a5fa}.muted{color:#94a3b8;font-size:13px}
</style></head>
<body>
<h1>ตารางกินยา</h1>
<div class="cards">
  <div class="card"><span>จำนวนมื้อ/วัน</span><b>${current.schedule.length}</b></div>
  <div class="card ${next ? 'ok' : 'warn'}"><span>มื้อถัดไป (วันนี้)</span>
    <b>${next ? next.time + ' · อีก ' + next.inMinutes + ' นาที' : 'ไม่มีแล้ว'}</b></div>
  <div class="card"><span>แหล่งข้อมูล</span><b>${current.source === 'saved' ? 'บันทึกไว้' : 'ค่าเริ่มต้น'}</b></div>
  <div class="card"><span>อัปเดตล่าสุด</span><b style="font-size:14px">${current.updatedAt ? esc(current.updatedAt.slice(0, 19).replace('T', ' ')) : '-'}</b></div>
</div>
<table><thead><tr><th>เวลา</th><th>ชื่อมื้อ</th><th></th></tr></thead>
<tbody id="rows">${rows}</tbody></table>
<div class="row">
  <button type="button" id="add" class="ghost">+ เพิ่มมื้อ</button>
  <button type="button" id="save">บันทึกตาราง</button>
  <button type="button" id="reset" class="ghost">คืนค่าเริ่มต้น</button>
</div>
<div id="out">พร้อมแก้ไข — กด "บันทึกตาราง" เพื่อส่งเข้าเครื่อง</div>
<p class="muted">กล่องยาดึงตารางนี้เอง <b>ตอนบูต</b> และ <b>ทุก 10 นาที</b> (หรือพิมพ์ <code>ตาราง</code> ใน Telegram เพื่อดึงทันที)<br>
ชื่อมื้อควรเป็นอักษรอังกฤษ/ตัวเลข ไม่เกิน ${LABEL_MAX} ตัว เพราะจอ OLED แสดงภาษาไทยไม่ได้ (Telegram แสดงได้ปกติ)<br>
API: <a href="/api/schedule">/api/schedule</a> · <a href="/api/report.csv">/api/report.csv</a> ·
<a href="/">dashboard</a> · <a href="/report">รายงานย้อนหลัง</a> · <a href="/enroll">ลงทะเบียนใบหน้า</a></p>
<script>
const $ = (id) => document.getElementById(id);
const out = (v) => { $('out').textContent = typeof v === 'string' ? v : JSON.stringify(v, null, 2); };

function addRow(t, l) {
  const tr = document.createElement('tr');
  tr.innerHTML = '<td><input type="time" class="t" value="' + (t || '09:00') + '"></td>' +
                 '<td><input type="text" class="l" maxlength="${LABEL_MAX}" value="' + (l || '') + '"></td>' +
                 '<td><button type="button" class="del">✕</button></td>';
  $('rows').appendChild(tr);
}
$('rows').addEventListener('click', (e) => {
  if (!e.target.classList.contains('del')) return;
  if ($('rows').querySelectorAll('tr').length <= 1) { out('ต้องเหลืออย่างน้อย 1 มื้อ'); return; }
  e.target.closest('tr').remove();
});
$('add').onclick = () => addRow('09:00', '');
$('save').onclick = async () => {
  const schedule = [];
  for (const tr of $('rows').querySelectorAll('tr')) {
    const t = tr.querySelector('.t').value;
    const label = tr.querySelector('.l').value;
    if (!/^\d{2}:\d{2}$/.test(t)) { out('เวลายังไม่ครบ: ' + (t || '(ว่าง)')); return; }
    const parts = t.split(':');
    schedule.push({ hour: Number(parts[0]), minute: Number(parts[1]), label });
  }
  const r = await fetch('/api/schedule', {
    method: 'POST', headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ schedule })
  });
  const data = await r.json();
  out({ status: r.status, response: data });
  if (data.ok) setTimeout(() => location.reload(), 900);
};
$('reset').onclick = async () => {
  const r = await fetch('/api/schedule/reset', { method: 'POST' });
  out({ status: r.status, response: await r.json() });
  if (r.ok) setTimeout(() => location.reload(), 900);
};
</script>
</body></html>`;
}

// ---------------------------------------------------------------- server
const server = http.createServer(async (req, res) => {
  const parsed = url.parse(req.url, true);
  const pathname = parsed.pathname;
  const reqOrigin = req.headers.origin || '';

  try {
    if (req.method === 'POST' && pathname === '/api/events') {
      const raw = await readBody(req);
      let evt;
      try {
        evt = JSON.parse(raw.toString('utf8'));
      } catch {
        return sendJson(res, 400, { error: 'invalid json' }, reqOrigin);
      }
      evt.receivedAt = new Date().toISOString();
      await fs.appendFile(EVENTS_FILE, JSON.stringify(evt) + '\n');
      await rotateEventsIfNeeded();
      console.log('[event]', evt.type, evt.detail || '');
      return sendJson(res, 201, { ok: true }, reqOrigin);
    }

    if (req.method === 'GET' && pathname === '/api/events') {
      const limit = Math.min(Number(parsed.query.limit) || 100, 1000);
      const events = await loadEvents();
      return sendJson(res, 200, events.slice(-limit), reqOrigin);
    }

    if (req.method === 'GET' && pathname === '/api/state') {
      const date = parsed.query.date || todayStr();
      const events = await loadEvents();
      return sendJson(res, 200, summarize(events, date), reqOrigin);
    }

    // สรุปรายวันหลายวัน: /api/report?from=2026-11-16&to=2026-11-22 (ค่าเริ่มต้น = 7 วันล่าสุด)
    if (req.method === 'GET' && pathname === '/api/report') {
      const to = String(parsed.query.to || todayStr());
      const from = String(
        parsed.query.from || fmtDate(new Date(Date.now() - 6 * 24 * 60 * 60 * 1000))
      );
      if (!parseDate(from) || !parseDate(to)) {
        return sendJson(res, 400, { error: 'รูปแบบวันที่ต้องเป็น YYYY-MM-DD' }, reqOrigin);
      }
      const events = await loadEvents();
      return sendJson(res, 200, reportFor(events, from, to), reqOrigin);
    }

    // ตารางยา: อ่าน/บันทึก (เฟิร์มแวร์ GET /api/schedule ไปใช้เอง)
    if (req.method === 'GET' && pathname === '/api/schedule') {
      const cur = await readSchedule();
      return sendJson(res, 200, { ok: true, count: cur.schedule.length, ...cur }, reqOrigin);
    }

    if (req.method === 'POST' && pathname === '/api/schedule') {
      const raw = await readBody(req, 64 * 1024);
      let body;
      try {
        body = JSON.parse(raw.toString('utf8'));
      } catch {
        return sendJson(res, 400, { ok: false, error: 'invalid json' }, reqOrigin);
      }
      const norm = normalizeSchedule(body && body.schedule);
      if (!norm.ok) return sendJson(res, 400, { ok: false, error: norm.error }, reqOrigin);
      const saved = saveSchedule(norm.schedule);
      console.log('[schedule] saved', norm.schedule.length, 'มื้อ');
      return sendJson(res, 200, { ok: true, count: norm.schedule.length, schedule: norm.schedule, updatedAt: saved.updatedAt }, reqOrigin);
    }

    if (req.method === 'POST' && pathname === '/api/schedule/reset') {
      const saved = saveSchedule(DEFAULT_SCHEDULE);
      console.log('[schedule] reset to default');
      return sendJson(res, 200, { ok: true, count: DEFAULT_SCHEDULE.length, schedule: DEFAULT_SCHEDULE, updatedAt: saved.updatedAt }, reqOrigin);
    }

    // รายงานเป็นไฟล์ CSV (เปิดใน Excel)
    if (req.method === 'GET' && pathname === '/api/report.csv') {
      const to = String(parsed.query.to || todayStr());
      const from = String(
        parsed.query.from || fmtDate(new Date(Date.now() - 6 * 24 * 60 * 60 * 1000))
      );
      if (!parseDate(from) || !parseDate(to)) {
        return sendJson(res, 400, { error: 'รูปแบบวันที่ต้องเป็น YYYY-MM-DD' }, reqOrigin);
      }
      const events = await loadEvents();
      const csv = reportCsv(reportFor(events, from, to));
      res.writeHead(200, {
        'Content-Type': 'text/csv; charset=utf-8',
        'Content-Disposition': `attachment; filename="medbox-${from}_${to}.csv"`,
        'Content-Length': Buffer.byteLength(csv),
        'Access-Control-Allow-Origin': reqOrigin || '*',
      });
      return res.end(csv);
    }

    if (req.method === 'POST' && pathname === '/api/face/verify') {
      const img = await readBody(req);
      const file = path.join(FACES_DIR, `${Date.now()}.jpg`);
      await fs.writeFile(file, img);
      const savedAs = path.basename(file);
      console.log('[face] saved', file, img.length, 'bytes');

      // โหมดจำลองไว้ซ้อมระบบโดยไม่ต้องมีคนจริง: FACE_VERDICT=allow|deny
      if (FACE_VERDICT === 'allow' || FACE_VERDICT === 'deny') {
        return sendJson(res, 200, { match: FACE_VERDICT === 'allow', source: 'env', savedAs }, reqOrigin);
      }

      const result = await runRecognizer(['match', file]);
      if (result.ok === false) {
        // ตัวรู้จำเรียกไม่ได้/อ่านภาพไม่ได้ -> บอกตามตรงว่าไม่ผ่าน ห้ามเดาว่าผ่าน
        console.log('[face] recognizer error:', result.error);
        return sendJson(res, 501, {
          match: false,
          reason: 'face recognizer unavailable',
          detail: result.error,
          hint: 'ตรวจเครื่องมือด้วย: python3 scripts/face_recog.py selftest',
          savedAs,
        }, reqOrigin);
      }

      console.log('[face]', result.match ? 'MATCH' : 'NO MATCH',
        result.name || result.reason || '', 'conf=' + (result.confidence ?? '-'));
      return sendJson(res, 200, {
        match: !!result.match,
        name: result.name || null,
        reason: result.reason || null,
        confidence: result.confidence ?? null,
        threshold: result.threshold ?? FACE_THRESHOLD,
        faces: result.faces ?? null,
        enrolled: result.enrolled ?? null,
        source: 'lbph',
        savedAs,
      }, reqOrigin);
    }

    if (req.method === 'POST' && pathname === '/api/face/enroll') {
      const name = String(parsed.query.name || '').trim();
      if (!name) {
        return sendJson(res, 400, {
          error: 'ต้องระบุชื่อ',
          usage: 'POST /api/face/enroll?name=ยาย  (body = ภาพ JPEG)',
        }, reqOrigin);
      }
      const img = await readBody(req);
      if (!img.length) return sendJson(res, 400, { error: 'body ว่าง (ต้องส่งภาพ JPEG)' }, reqOrigin);

      const tmp = path.join(FACES_DIR, `enroll-tmp-${Date.now()}.jpg`);
      await fs.writeFile(tmp, img);
      const result = await runRecognizer(['enroll', name, tmp]);
      if (result.ok === false) {
        await fs.rm(tmp, { force: true }); // เก็บเฉพาะภาพที่ใช้ลงทะเบียนได้
        console.log('[face] enroll failed:', result.error);
        return sendJson(res, 422, { ok: false, name, error: result.error }, reqOrigin);
      }

      const keep = path.join(FACES_DIR, `enroll-${result.name}-${Date.now()}.jpg`);
      await fs.rename(tmp, keep);
      console.log('[face] enrolled', result.name, 'samples=' + result.samples);
      return sendJson(res, 201, {
        ok: true,
        name: result.name,
        samples: result.samples,
        facesInImage: result.facesInImage,
        savedAs: path.basename(keep),
      }, reqOrigin);
    }

    if (req.method === 'GET' && pathname === '/api/face/enrolled') {
      const people = await enrolledPeople();
      return sendJson(res, 200, {
        total: people.length,
        threshold: FACE_THRESHOLD,
        samples: people.reduce((sum, p) => sum + p.samples, 0),
        people,
      }, reqOrigin);
    }

    if (req.method === 'GET' && (pathname === '/' || pathname === '/index.html')) {
      const events = await loadEvents();
      const html = dashboardHtml(summarize(events, todayStr()), events.slice(-30));
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
      return res.end(html);
    }

    if (req.method === 'GET' && (pathname === '/enroll' || pathname === '/enroll.html')) {
      const people = await enrolledPeople();
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
      return res.end(enrollHtml(people, FACE_THRESHOLD));
    }

    // หน้ารายงานย้อนหลัง (ฟอร์มเลือกช่วงวันที่)
    if (req.method === 'GET' && pathname === '/report') {
      const to = String(parsed.query.to || todayStr());
      const from = String(
        parsed.query.from || fmtDate(new Date(Date.now() - 6 * 24 * 60 * 60 * 1000))
      );
      const events = await loadEvents();
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
      return res.end(reportHtml(reportFor(events, from, to)));
    }

    // หน้าปรับตารางยา (บันทึกฝั่งเซิร์ฟเวอร์ -> เครื่องดึงไปใช้ ไม่ต้องแฟลชใหม่)
    if (req.method === 'GET' && pathname === '/schedule') {
      const cur = await readSchedule();
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
      return res.end(scheduleHtml(cur, nextDose(cur.schedule)));
    }

    // Local logs from ESP8266 (offline fallback)
    if (req.method === 'GET' && pathname === '/api/local-logs') {
      const limit = Math.min(Number(parsed.query.limit) || 100, 1000);
      // Read local events file from device (if synced) or accept POST from device
      // This endpoint is for the device to POST local logs, not GET
      return sendJson(res, 405, { error: 'Use POST to send local logs from device' }, reqOrigin);
    }

    if (req.method === 'POST' && pathname === '/api/local-logs') {
      const raw = await readBody(req);
      let events;
      try {
        events = JSON.parse(raw.toString('utf8'));
      } catch {
        return sendJson(res, 400, { error: 'invalid json' }, reqOrigin);
      }
      if (!Array.isArray(events)) {
        return sendJson(res, 400, { error: 'expected array of events' }, reqOrigin);
      }
      let count = 0;
      for (const evt of events) {
        if (evt && evt.type && evt.time) {
          evt.receivedAt = new Date().toISOString();
          await fs.appendFile(EVENTS_FILE, JSON.stringify(evt) + '\n');
          count++;
        }
      }
      await rotateEventsIfNeeded();
      console.log('[local-logs] received', count, 'events from device');
      return sendJson(res, 200, { ok: true, received: count }, reqOrigin);
    }

    if (req.method === 'GET' && pathname === '/api/health') {
      const people = await enrolledPeople();
      const sched = await readSchedule();
      return sendJson(res, 200, {
        ok: true,
        port: PORT,
        facesDir: FACES_DIR,
        schedule: { count: sched.schedule.length, source: sched.source, updatedAt: sched.updatedAt },
        face: {
          recognizer: FACE_VERDICT ? `env:${FACE_VERDICT}` : 'lbph',
          scriptFound: fssync.existsSync(FACE_SCRIPT),
          python: FACE_PYTHON,
          threshold: FACE_THRESHOLD,
          enrolled: people.length,
          samples: people.reduce((sum, p) => sum + p.samples, 0),
        },
      }, reqOrigin);
    }

    sendJson(res, 404, { error: 'not found' }, reqOrigin);
  } catch (err) {
    console.error('[error]', err.message);
    sendJson(res, 500, { error: err.message }, reqOrigin);
  }
});

server.listen(PORT, '0.0.0.0', async () => {
  const people = await enrolledPeople();
  console.log(`MedBox backend -> http://0.0.0.0:${PORT}`);
  console.log(`  events: ${EVENTS_FILE}`);
  console.log(`  faces : ${FACES_DIR}`);
  console.log(
    `  face  : ${FACE_VERDICT ? 'env:' + FACE_VERDICT : 'lbph'} | script ${fssync.existsSync(FACE_SCRIPT) ? 'ok' : 'MISSING'} | ` +
      `${people.length} คน (${people.reduce((s, p) => s + p.samples, 0)} รูป) | threshold ${FACE_THRESHOLD}`
  );
  const sched = await readSchedule();
  console.log(
    `  doses : ${sched.schedule.length} มื้อ/วัน (${sched.source}) -> แก้ได้ที่ http://<ip>:${PORT}/schedule`
  );
});

