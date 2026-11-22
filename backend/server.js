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
const fs = require('fs');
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
const FACE_TIMEOUT_MS = Number(process.env.FACE_TIMEOUT_MS || 20000);

fs.mkdirSync(DATA_DIR, { recursive: true });
fs.mkdirSync(FACES_DIR, { recursive: true });
fs.mkdirSync(FACE_ENROLL_DIR, { recursive: true });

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

function sendJson(res, code, obj) {
  const body = JSON.stringify(obj);
  res.writeHead(code, {
    'Content-Type': 'application/json; charset=utf-8',
    'Access-Control-Allow-Origin': '*',
    'Content-Length': Buffer.byteLength(body),
  });
  res.end(body);
}

function todayStr() {
  const d = new Date();
  const p = (n) => String(n).padStart(2, '0');
  return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())}`;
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
function enrolledPeople() {
  if (!fs.existsSync(FACE_ENROLL_DIR)) return [];
  const exts = ['.pgm', '.jpg', '.jpeg', '.png'];
  return fs
    .readdirSync(FACE_ENROLL_DIR, { withFileTypes: true })
    .filter((d) => d.isDirectory())
    .map((d) => ({
      name: d.name,
      samples: fs
        .readdirSync(path.join(FACE_ENROLL_DIR, d.name))
        .filter((f) => exts.includes(path.extname(f).toLowerCase())).length,
    }))
    .filter((p) => p.samples > 0);
}

function loadEvents() {
  if (!fs.existsSync(EVENTS_FILE)) return [];
  return fs
    .readFileSync(EVENTS_FILE, 'utf8')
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
<a href="/api/events?limit=50">/api/events</a></p>
</body></html>`;
}

// ---------------------------------------------------------------- server
const server = http.createServer(async (req, res) => {
  const parsed = url.parse(req.url, true);
  const pathname = parsed.pathname;

  try {
    if (req.method === 'POST' && pathname === '/api/events') {
      const raw = await readBody(req);
      let evt;
      try {
        evt = JSON.parse(raw.toString('utf8'));
      } catch {
        return sendJson(res, 400, { error: 'invalid json' });
      }
      evt.receivedAt = new Date().toISOString();
      fs.appendFileSync(EVENTS_FILE, JSON.stringify(evt) + '\n');
      console.log('[event]', evt.type, evt.detail || '');
      return sendJson(res, 201, { ok: true });
    }

    if (req.method === 'GET' && pathname === '/api/events') {
      const limit = Math.min(Number(parsed.query.limit) || 100, 1000);
      return sendJson(res, 200, loadEvents().slice(-limit));
    }

    if (req.method === 'GET' && pathname === '/api/state') {
      const date = parsed.query.date || todayStr();
      return sendJson(res, 200, summarize(loadEvents(), date));
    }

    if (req.method === 'POST' && pathname === '/api/face/verify') {
      const img = await readBody(req);
      const file = path.join(FACES_DIR, `${Date.now()}.jpg`);
      fs.writeFileSync(file, img);
      const savedAs = path.basename(file);
      console.log('[face] saved', file, img.length, 'bytes');

      // โหมดจำลองไว้ซ้อมระบบโดยไม่ต้องมีคนจริง: FACE_VERDICT=allow|deny
      if (FACE_VERDICT === 'allow' || FACE_VERDICT === 'deny') {
        return sendJson(res, 200, { match: FACE_VERDICT === 'allow', source: 'env', savedAs });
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
        });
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
      });
    }

    if (req.method === 'POST' && pathname === '/api/face/enroll') {
      const name = String(parsed.query.name || '').trim();
      if (!name) {
        return sendJson(res, 400, {
          error: 'ต้องระบุชื่อ',
          usage: 'POST /api/face/enroll?name=ยาย  (body = ภาพ JPEG)',
        });
      }
      const img = await readBody(req);
      if (!img.length) return sendJson(res, 400, { error: 'body ว่าง (ต้องส่งภาพ JPEG)' });

      const tmp = path.join(FACES_DIR, `enroll-tmp-${Date.now()}.jpg`);
      fs.writeFileSync(tmp, img);
      const result = await runRecognizer(['enroll', name, tmp]);
      if (result.ok === false) {
        fs.rmSync(tmp, { force: true }); // เก็บเฉพาะภาพที่ใช้ลงทะเบียนได้
        console.log('[face] enroll failed:', result.error);
        return sendJson(res, 422, { ok: false, name, error: result.error });
      }

      const keep = path.join(FACES_DIR, `enroll-${result.name}-${Date.now()}.jpg`);
      fs.renameSync(tmp, keep);
      console.log('[face] enrolled', result.name, 'samples=' + result.samples);
      return sendJson(res, 201, {
        ok: true,
        name: result.name,
        samples: result.samples,
        facesInImage: result.facesInImage,
        savedAs: path.basename(keep),
      });
    }

    if (req.method === 'GET' && pathname === '/api/face/enrolled') {
      const people = enrolledPeople();
      return sendJson(res, 200, {
        total: people.length,
        threshold: FACE_THRESHOLD,
        samples: people.reduce((sum, p) => sum + p.samples, 0),
        people,
      });
    }

    if (req.method === 'GET' && (pathname === '/' || pathname === '/index.html')) {
      const events = loadEvents();
      const html = dashboardHtml(summarize(events, todayStr()), events.slice(-30));
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
      return res.end(html);
    }

    if (req.method === 'GET' && pathname === '/api/health') {
      const people = enrolledPeople();
      return sendJson(res, 200, {
        ok: true,
        port: PORT,
        facesDir: FACES_DIR,
        face: {
          recognizer: FACE_VERDICT ? `env:${FACE_VERDICT}` : 'lbph',
          scriptFound: fs.existsSync(FACE_SCRIPT),
          python: FACE_PYTHON,
          threshold: FACE_THRESHOLD,
          enrolled: people.length,
          samples: people.reduce((sum, p) => sum + p.samples, 0),
        },
      });
    }

    sendJson(res, 404, { error: 'not found' });
  } catch (err) {
    console.error('[error]', err.message);
    sendJson(res, 500, { error: err.message });
  }
});

server.listen(PORT, '0.0.0.0', () => {
  const people = enrolledPeople();
  console.log(`MedBox backend -> http://0.0.0.0:${PORT}`);
  console.log(`  events: ${EVENTS_FILE}`);
  console.log(`  faces : ${FACES_DIR}`);
  console.log(
    `  face  : ${FACE_VERDICT ? 'env:' + FACE_VERDICT : 'lbph'} | script ${fs.existsSync(FACE_SCRIPT) ? 'ok' : 'MISSING'} | ` +
      `${people.length} คน (${people.reduce((s, p) => s + p.samples, 0)} รูป) | threshold ${FACE_THRESHOLD}`
  );
});

