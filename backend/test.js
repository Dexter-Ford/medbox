#!/usr/bin/env node
/**
 * backend/test.js — เทสต์ API ของ backend (ไม่ต้องใช้ฮาร์ดแวร์)
 *
 *   node --test backend/test.js
 *
 * ใช้ node:test ที่มีในตัว (ไม่ต้อง npm install) และรัน server จริง
 * บนพอร์ตชั่วคราว + DATA_DIR ชั่วคราว เพื่อไม่ให้ปนข้อมูลจริง
 */
'use strict';

const { test, before, after } = require('node:test');
const assert = require('node:assert/strict');
const { spawn, execFileSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const zlib = require('node:zlib');

const PORT = Number(process.env.TEST_PORT || 3311);
const BASE = `http://127.0.0.1:${PORT}`;
const TMP_DATA = fs.mkdtempSync(path.join(os.tmpdir(), 'medbox-test-'));
const FACE_SCRIPT = path.join(__dirname, '..', 'scripts', 'face_recog.py');
let child;

/** เครื่องนี้มี OpenCV (cv2) ให้ตัวรู้จำใบหน้าใช้หรือไม่ */
const CV2_AVAILABLE = (() => {
  try {
    execFileSync('python3', ['-c', 'import cv2'], { stdio: 'ignore', timeout: 20000 });
    return true;
  } catch {
    return false;
  }
})();

const CRC_TABLE = (() => {
  const table = new Int32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    table[n] = c;
  }
  return table;
})();

function crc32(buf) {
  let c = -1;
  for (const byte of buf) c = CRC_TABLE[(c ^ byte) & 0xff] ^ (c >>> 8);
  return (c ^ -1) >>> 0;
}

function pngChunk(type, data) {
  const len = Buffer.alloc(4);
  len.writeUInt32BE(data.length);
  const typeBuf = Buffer.from(type, 'ascii');
  const crc = Buffer.alloc(4);
  crc.writeUInt32BE(crc32(Buffer.concat([typeBuf, data])));
  return Buffer.concat([len, typeBuf, data, crc]);
}

/** ภาพ PNG สีเทาเรียบ ๆ (ไม่มีใบหน้า) ไว้ทดสอบเส้นทาง "ไม่พบใบหน้า" */
function solidPng(width, height, gray = 200) {
  const stride = width * 3 + 1;
  const raw = Buffer.alloc(stride * height, gray);
  for (let y = 0; y < height; y++) raw[y * stride] = 0; // filter = none
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(width, 0);
  ihdr.writeUInt32BE(height, 4);
  ihdr[8] = 8; // bit depth
  ihdr[9] = 2; // color type = RGB
  return Buffer.concat([
    Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]),
    pngChunk('IHDR', ihdr),
    pngChunk('IDAT', zlib.deflateSync(raw)),
    pngChunk('IEND', Buffer.alloc(0)),
  ]);
}

function todayStr() {
  const d = new Date();
  const p = (n) => String(n).padStart(2, '0');
  return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())}`;
}

async function waitForHealth(timeoutMs = 15000) {
  const t0 = Date.now();
  while (Date.now() - t0 < timeoutMs) {
    try {
      const res = await fetch(`${BASE}/api/health`);
      if (res.ok) return res.json();
    } catch {
      /* server ยังไม่ขึ้น */
    }
    await new Promise((r) => setTimeout(r, 150));
  }
  throw new Error('backend ไม่ตอบ /api/health');
}

before(async () => {
  child = spawn(process.execPath, [path.join(__dirname, 'server.js')], {
    env: { ...process.env, PORT: String(PORT), DATA_DIR: TMP_DATA, FACE_VERDICT: '' },
    stdio: ['ignore', 'pipe', 'pipe'],
  });
  child.stdout.resume();
  child.stderr.resume();
  await waitForHealth();
});

after(() => {
  if (child) child.kill();
  fs.rmSync(TMP_DATA, { recursive: true, force: true });
});

test('/api/health ตอบ ok + บอกสถานะตัวรู้จำใบหน้า', async () => {
  const res = await fetch(`${BASE}/api/health`);
  assert.equal(res.status, 200);
  const body = await res.json();
  assert.equal(body.ok, true);
  assert.equal(body.port, PORT);
  assert.ok(body.face, 'ต้องมีข้อมูล face');
  assert.equal(body.face.enrolled, 0);
  assert.equal(body.face.scriptFound, true, 'ต้องเห็น scripts/face_recog.py');
  assert.equal(typeof body.face.threshold, 'number');
});

test('POST /api/events เก็บ log แล้ว /api/events + /api/state เห็นข้อมูล', async () => {
  const date = todayStr();
  const events = [
    { type: 'remind', detail: 'ถึงเวลากินยา', pills: 30, time: `${date} 08:00:00` },
    { type: 'taken', detail: 'กินยาแล้ว', pills: 29, time: `${date} 08:02:11` },
    { type: 'missed', detail: 'ลืมกินยา', pills: 28, time: `${date} 12:20:00` },
  ];
  for (const evt of events) {
    const res = await fetch(`${BASE}/api/events`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(evt),
    });
    assert.equal(res.status, 201);
    assert.deepEqual(await res.json(), { ok: true });
  }

  const list = await (await fetch(`${BASE}/api/events?limit=10`)).json();
  assert.equal(list.length, 3);
  assert.equal(list[0].type, 'remind');
  assert.ok(list[0].receivedAt, 'ต้องมี receivedAt ที่ server เติมให้');

  const state = await (await fetch(`${BASE}/api/state?date=${date}`)).json();
  assert.equal(state.taken, 1);
  assert.equal(state.missed, 1);
  assert.equal(state.remind, 1);
  assert.equal(state.pillsLeft, 28);
  assert.equal(state.events, 3);
});

test('POST /api/events ที่ JSON เสีย -> 400', async () => {
  const res = await fetch(`${BASE}/api/events`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: '{not-json',
  });
  assert.equal(res.status, 400);
  assert.equal((await res.json()).error, 'invalid json');
});

test('POST /api/face/verify ภาพเสีย -> 501 + เก็บภาพไว้ (ไม่เดาว่าผ่าน)', async () => {
  const jpeg = Buffer.from([0xff, 0xd8, 0xff, 0xd9]); // JPEG ขนาดจิ๋ว อ่านไม่ได้
  const res = await fetch(`${BASE}/api/face/verify`, {
    method: 'POST',
    headers: { 'Content-Type': 'image/jpeg' },
    body: jpeg,
  });
  assert.equal(res.status, 501);
  const body = await res.json();
  assert.equal(body.match, false);
  assert.equal(body.reason, 'face recognizer unavailable');
  assert.ok(body.savedAs, 'ต้องบอกชื่อไฟล์ที่บันทึก');
  assert.ok(fs.existsSync(path.join(TMP_DATA, 'faces', body.savedAs)));
});

test('POST /api/face/verify ภาพไม่มีใบหน้า -> 200 match:false', async () => {
  const res = await fetch(`${BASE}/api/face/verify`, {
    method: 'POST',
    headers: { 'Content-Type': 'image/png' },
    body: solidPng(320, 240),
  });
  const body = await res.json();
  if (!CV2_AVAILABLE) {
    // เครื่องที่ไม่มี OpenCV ต้องตอบ 501 อย่างตรงไปตรงมา ไม่ใช่ผ่าน
    assert.equal(res.status, 501);
    assert.equal(body.match, false);
    return;
  }
  assert.equal(res.status, 200);
  assert.equal(body.match, false);
  assert.equal(body.reason, 'ไม่พบใบหน้าในภาพ');
  assert.equal(body.source, 'lbph');
  assert.equal(body.faces, 0);
});

test('POST /api/face/enroll ไม่ระบุชื่อ -> 400', async () => {
  const res = await fetch(`${BASE}/api/face/enroll`, {
    method: 'POST',
    headers: { 'Content-Type': 'image/png' },
    body: solidPng(120, 120),
  });
  assert.equal(res.status, 400);
  assert.equal((await res.json()).error, 'ต้องระบุชื่อ');
});

test('POST /api/face/enroll ภาพไม่มีใบหน้า -> 422 และไม่ทิ้งไฟล์ขยะ', async () => {
  const res = await fetch(`${BASE}/api/face/enroll?name=ยาย`, {
    method: 'POST',
    headers: { 'Content-Type': 'image/png' },
    body: solidPng(320, 240),
  });
  assert.equal(res.status, 422);
  const body = await res.json();
  assert.equal(body.ok, false);
  assert.ok(body.error, 'ต้องบอกเหตุผลที่ลงทะเบียนไม่ได้');
  const leftovers = fs
    .readdirSync(path.join(TMP_DATA, 'faces'))
    .filter((f) => f.startsWith('enroll-tmp-'));
  assert.deepEqual(leftovers, [], 'ต้องลบภาพชั่วคราวที่ใช้ไม่ได้');
});

test('GET /api/face/enrolled ตอนยังไม่มีใครลงทะเบียน', async () => {
  const res = await fetch(`${BASE}/api/face/enrolled`);
  assert.equal(res.status, 200);
  const body = await res.json();
  assert.equal(body.total, 0);
  assert.deepEqual(body.people, []);
});

test('scripts/face_recog.py selftest (ท่อ LBPH เทรน+ทำนายได้)', (t) => {
  if (!CV2_AVAILABLE) {
    t.skip('เครื่องนี้ไม่มี OpenCV');
    return;
  }
  const out = execFileSync('python3', [FACE_SCRIPT, 'selftest'], { encoding: 'utf8' });
  const body = JSON.parse(out.trim().split('\n').filter(Boolean).pop());
  assert.equal(body.ok, true);
  assert.equal(body.labelA, 0);
  assert.equal(body.labelB, 1);
  assert.ok(body.distA < body.distB, 'คนเดิมต้องได้ระยะใกล้กว่าคนอื่น');
});

test('GET หน้าที่ไม่มี -> 404', async () => {
  const res = await fetch(`${BASE}/api/does-not-exist`);
  assert.equal(res.status, 404);
  assert.equal((await res.json()).error, 'not found');
});

test('GET / แสดง dashboard (HTML ภาษาไทย)', async () => {
  const res = await fetch(`${BASE}/`);
  assert.equal(res.status, 200);
  assert.match(res.headers.get('content-type'), /text\/html/);
  const html = await res.text();
  assert.match(html, /กล่องยา/);
  assert.match(html, /href="\/enroll"/, 'dashboard ต้องมีลิงก์ไปหน้าลงทะเบียนใบหน้า');
});

test('GET /enroll แสดงหน้าลงทะเบียนใบหน้า (ใช้กล้องในเบราว์เซอร์)', async () => {
  const res = await fetch(`${BASE}/enroll`);
  assert.equal(res.status, 200);
  assert.match(res.headers.get('content-type'), /text\/html/);
  const html = await res.text();
  assert.match(html, /ลงทะเบียนใบหน้า/);
  assert.match(html, /getUserMedia/);
  assert.match(html, /api\/face\/enroll/);
});

test('GET /api/report สรุปหลายวัน + คำนวณความสม่ำเสมอ', async () => {
  const date = todayStr();
  const res = await fetch(`${BASE}/api/report?from=${date}&to=${date}`);
  assert.equal(res.status, 200);
  const body = await res.json();
  assert.equal(body.from, date);
  assert.equal(body.to, date);
  assert.equal(body.days.length, 1);
  assert.equal(body.days[0].date, date);
  assert.equal(body.totals.taken, 1);
  assert.equal(body.totals.missed, 1);
  assert.equal(body.totals.remind, 1);
  assert.equal(body.adherence, 50, 'กิน 1 ลืม 1 = 50%');
});

test('GET /api/report วันที่ผิดรูปแบบ -> 400', async () => {
  const res = await fetch(`${BASE}/api/report?from=22-11-2026&to=${todayStr()}`);
  assert.equal(res.status, 400);
  assert.equal((await res.json()).error, 'รูปแบบวันที่ต้องเป็น YYYY-MM-DD');
});

test('GET /report แสดงหน้ารายงานย้อนหลัง (HTML)', async () => {
  const date = todayStr();
  const res = await fetch(`${BASE}/report?from=${date}&to=${date}`);
  assert.equal(res.status, 200);
  assert.match(res.headers.get('content-type'), /text\/html/);
  const html = await res.text();
  assert.match(html, /รายงานย้อนหลัง/);
  assert.match(html, /ความสม่ำเสมอ/);
  assert.match(html, /50%/);
});

test('GET /api/schedule ค่าเริ่มต้น 3 มื้อ (08:00/12:00/18:00)', async () => {
  const res = await fetch(`${BASE}/api/schedule`);
  assert.equal(res.status, 200);
  const body = await res.json();
  assert.equal(body.ok, true);
  assert.equal(body.count, 3);
  assert.deepEqual(
    body.schedule.map((d) => `${d.hour}:${d.minute}`),
    ['8:0', '12:0', '18:0']
  );
  assert.equal(body.source, 'default');
});

test('POST /api/schedule บันทึกตารางใหม่ -> อ่านกลับได้ + เรียงเวลาให้', async () => {
  const res = await fetch(`${BASE}/api/schedule`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({
      schedule: [
        { hour: 20, minute: 30, label: 'Before bed' },
        { hour: 7, minute: 15, label: '' }, // ไม่มีชื่อ -> ระบบตั้งให้เอง
      ],
    }),
  });
  assert.equal(res.status, 200);
  const saved = await res.json();
  assert.equal(saved.ok, true);
  assert.equal(saved.count, 2);

  const again = await (await fetch(`${BASE}/api/schedule`)).json();
  assert.equal(again.source, 'saved');
  assert.deepEqual(again.schedule.map((d) => `${d.hour}:${d.minute}`), ['7:15', '20:30']);
  assert.equal(again.schedule[0].label, 'Dose 07:15');
  assert.equal(again.schedule[1].label, 'Before bed');
});

test('POST /api/schedule ข้อมูลผิด -> 400 (ว่าง/ชั่วโมงเกิน/นาทีเกิน/ซ้ำ/เกิน 8 มื้อ)', async () => {
  const bad = [
    { schedule: [] },
    { schedule: [{ hour: 25, minute: 0 }] },
    { schedule: [{ hour: 8, minute: 61 }] },
    { schedule: [{ hour: 8, minute: 0 }, { hour: 8, minute: 0 }] },
    { schedule: Array.from({ length: 9 }, (_, i) => ({ hour: i, minute: 0 })) },
  ];
  for (const body of bad) {
    const res = await fetch(`${BASE}/api/schedule`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body),
    });
    assert.equal(res.status, 400, 'ต้องปฏิเสธ: ' + JSON.stringify(body).slice(0, 70));
    assert.equal((await res.json()).ok, false);
  }
});

test('GET /schedule แสดงหน้าแก้ตารางยา + dashboard มีลิงก์', async () => {
  const res = await fetch(`${BASE}/schedule`);
  assert.equal(res.status, 200);
  assert.match(res.headers.get('content-type'), /text\/html/);
  const html = await res.text();
  assert.match(html, /ตารางกินยา/);
  assert.match(html, /api\/schedule/);
  assert.match(html, /type="time"/);
  const dash = await (await fetch(`${BASE}/`)).text();
  assert.match(dash, /href="\/schedule"/);
});

test('POST /api/schedule/reset คืนค่าเริ่มต้น 3 มื้อ', async () => {
  const res = await fetch(`${BASE}/api/schedule/reset`, { method: 'POST' });
  assert.equal(res.status, 200);
  assert.equal((await res.json()).count, 3);
  const again = await (await fetch(`${BASE}/api/schedule`)).json();
  assert.equal(again.schedule.length, 3);
  assert.equal(again.schedule[0].label, 'Morning 08:00');
});

test('GET /api/report.csv ตอบ CSV (BOM + TOTAL + ADHERENCE)', async () => {
  const date = todayStr();
  const res = await fetch(`${BASE}/api/report.csv?from=${date}&to=${date}`);
  assert.equal(res.status, 200);
  assert.match(res.headers.get('content-type'), /text\/csv/);
  assert.match(res.headers.get('content-disposition') || '', /attachment/);
  const buf = Buffer.from(await res.arrayBuffer());
  assert.deepEqual([...buf.subarray(0, 3)], [0xef, 0xbb, 0xbf], 'ต้องมี BOM ให้ Excel อ่านไทยได้');
  const text = buf.toString('utf8');
  assert.ok(text.includes('date,taken,missed,snooze,remind,faceFail,irPresent,pillsLeft,events'));
  assert.match(text, /TOTAL,1,1,/);
  assert.match(text, /ADHERENCE_%,50/);
});

test('GET /api/health บอกจำนวนมื้อในตารางยาด้วย', async () => {
  const body = await (await fetch(`${BASE}/api/health`)).json();
  assert.equal(body.schedule.count, 3);
});

