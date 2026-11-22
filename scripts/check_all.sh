#!/usr/bin/env sh
# check_all.sh — ตรวจสุขภาพทั้งโปรเจกต์ในคำสั่งเดียว (ใช้ก่อนส่งงาน/ก่อนเดโม)
#
# ใช้:
#   ./scripts/check_all.sh           # ครบ: ตัวรู้จำใบหน้า + เทสต์ backend + คอมไพล์ 4 สเก็ตช์
#   ./scripts/check_all.sh --quick   # เร็ว: ข้ามการคอมไพล์ (ตอนไม่มีบอร์ด/toolchain)
#
# จบแล้วสรุป PASS/FAIL และคืน exit code 1 ถ้ามีส่วนใดพัง
set -u

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
QUICK=0
for arg in "$@"; do
  case "$arg" in
    --quick|-q) QUICK=1 ;;
    -h|--help) sed -n '3,9p' "$0"; exit 0 ;;
    *) echo "[ERR] ไม่รู้จักตัวเลือก: $arg"; exit 2 ;;
  esac
done

NODE=${NODE:-$(command -v node 2>/dev/null || true)}
[ -n "$NODE" ] || NODE="$HOME/.local/bin/node"
if [ ! -x "$NODE" ]; then
  echo "[ERR] ไม่พบ node — ติดตั้งด้วย ./scripts/install_toolchain.sh"
  exit 1
fi

FAILED=0
pass() { printf '  [PASS] %s\n' "$1"; }
fail() { printf '  [FAIL] %s\n' "$1"; FAILED=$((FAILED + 1)); }

echo "== 1/3 ตัวรู้จำใบหน้า (python + OpenCV) =="
if python3 -c 'import cv2' >/dev/null 2>&1; then
  if python3 "$ROOT/scripts/face_recog.py" selftest >/tmp/medbox_face_selftest.json 2>/dev/null; then
    pass "face_recog.py selftest -> $(cat /tmp/medbox_face_selftest.json)"
  else
    fail "face_recog.py selftest"
  fi
else
  echo "  [SKIP] ไม่มี OpenCV (python3 -m pip install --user opencv-contrib-python-headless numpy)"
fi

echo "== 2/3 เทสต์ backend (node --test) =="
if (cd "$ROOT" && "$NODE" --test backend/test.js >/tmp/medbox_backend_test.log 2>&1); then
  CASES=$(grep -c '^✔' /tmp/medbox_backend_test.log 2>/dev/null || echo '?')
  pass "node --test backend/test.js ($CASES เคส)"
else
  fail "node --test backend/test.js (ดู /tmp/medbox_backend_test.log)"
  grep '✖' /tmp/medbox_backend_test.log 2>/dev/null | head -5
fi

echo "== 3/3 คอมไพล์เฟิร์มแวร์ =="
if [ "$QUICK" = "1" ]; then
  echo "  [SKIP] --quick"
elif [ -x "$HOME/.local/bin/arduino-cli" ] || command -v arduino-cli >/dev/null 2>&1; then
  if "$ROOT/scripts/build_all.sh" >/tmp/medbox_build_all.log 2>&1; then
    pass "build_all.sh (4 สเก็ตช์)"
  else
    fail "build_all.sh (ดู /tmp/medbox_build_all.log)"
  fi
else
  echo "  [SKIP] ไม่พบ arduino-cli"
fi

echo
if [ "$FAILED" = "0" ]; then
  echo "ผลรวม: ผ่านทั้งหมด ✅"
  exit 0
fi
echo "ผลรวม: ล้มเหลว $FAILED ส่วน ❌"
exit 1
