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
const { spawn } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const PORT = Number(process.env.TEST_PORT || 3311);
const BASE = `http://127.0.0.1:${PORT}`;
const TMP_DATA = fs.mkdtempSync(path.join(os.tmpdir(), 'medbox-test-'));
let child;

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

test('/api/health ตอบ ok', async () => {
  const res = await fetch(`${BASE}/api/health`);
  assert.equal(res.status, 200);
  const body = await res.json();
  assert.equal(body.ok, true);
  assert.equal(body.port, PORT);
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

test('POST /api/face/verify ยังไม่ตั้งค่า -> 501 + เก็บภาพไว้', async () => {
  const jpeg = Buffer.from([0xff, 0xd8, 0xff, 0xd9]); // JPEG ขนาดจิ๋ว
  const res = await fetch(`${BASE}/api/face/verify`, {
    method: 'POST',
    headers: { 'Content-Type': 'image/jpeg' },
    body: jpeg,
  });
  assert.equal(res.status, 501);
  const body = await res.json();
  assert.equal(body.match, false);
  assert.ok(body.savedAs, 'ต้องบอกชื่อไฟล์ที่บันทึก');
  assert.ok(fs.existsSync(path.join(TMP_DATA, 'faces', body.savedAs)));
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
});
