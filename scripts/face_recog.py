#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
scripts/face_recog.py — ตัวรู้จำใบหน้าของกล่องยา (OpenCV LBPH)

ใช้ cv2.face.LBPHFaceRecognizer จาก opencv-contrib (wheel สำเร็จรูป ไม่ต้อง compile dlib)
เทรนใหม่ทุกครั้งที่เรียก — ชุดภาพมีไม่กี่รูป ใช้เวลาไม่ถึงวินาที

ติดตั้งครั้งเดียว:
    python3 -m pip install --user opencv-contrib-python-headless numpy

ใช้งาน (ผลลัพธ์เป็น JSON บรรทัดเดียวที่ stdout — backend เอาไปใช้ต่อ):
    python3 scripts/face_recog.py enroll <ชื่อ> <ภาพ.jpg> [--dir backend/data/faces]
    python3 scripts/face_recog.py match  <ภาพ.jpg>        [--dir backend/data/faces] [--threshold 65]
    python3 scripts/face_recog.py info                    [--dir backend/data/faces]
    python3 scripts/face_recog.py selftest

โครงสร้างไฟล์ข้อมูล:
    <dir>/enrolled/<ชื่อ>/001.pgm   <- ใบหน้าที่ครอป + ปรับแสงแล้ว (100x100 เทา)
    <dir>/<timestamp>.jpg          <- ภาพดิบที่ ESP32-CAM ส่งเข้ามา (backend บันทึกเอง)

ความหมายของ ok / match:
    ok:false            = ระบบทำงานไม่ได้ (ไม่มี OpenCV / อ่านภาพไม่ได้ / ใช้คำสั่งผิด)
    ok:true match:false = ทำงานได้ แต่ยืนยันไม่ผ่าน (ไม่พบหน้า / หน้าไม่ตรงคนที่ลงทะเบียน)
LBPH ให้ค่า confidence เป็น "ระยะห่าง" — ยิ่งน้อยยิ่งเหมือน (<= threshold = ผ่าน)
"""
import json
import os
import re
import sys
import pickle

FACE_SIZE = (100, 100)
DEFAULT_THRESHOLD = 70.0   # ระยะ LBPH ที่ยอมรับว่าคนเดียวกัน (ยิ่งน้อยยิ่งเข้ม; ปรับด้วย --threshold / env FACE_THRESHOLD)

# Cache file for trained LBPH model
CACHE_FILE = 'lbph_model.pkl'


def emit(obj, code=0):
    print(json.dumps(obj, ensure_ascii=False))
    sys.exit(code)


def load_cv2():
    try:
        import cv2
        import numpy as np
    except Exception as exc:  # ติดตั้งไม่ครบ
        emit({
            'ok': False,
            'error': 'ยังไม่ได้ติดตั้ง OpenCV: %s' % exc,
            'hint': 'python3 -m pip install --user opencv-contrib-python-headless numpy',
        })
    if not hasattr(cv2, 'face'):
        emit({
            'ok': False,
            'error': 'OpenCV นี้ไม่มี cv2.face (ต้องเป็นรุ่น contrib)',
            'hint': 'python3 -m pip install --user opencv-contrib-python-headless',
        })
    try:
        # ปิด OpenCL: LBPH ทำงานบน CPU เร็วกว่าและเลี่ยง warning ของ Mesa/Rusticl
        cv2.ocl.setUseOpenCL(False)
    except Exception:
        pass
    return cv2, np


def safe_name(name):
    """กัน path traversal + อักขระที่ตั้งชื่อไฟล์ไม่ได้ (คงอักษรไทยไว้ได้)"""
    out = re.sub(r'[/\\:*?"<>|\x00-\x1f]', '_', (name or '').strip())
    return out.strip('. ')[:32]


def detect_faces(cv2, gray):
    cascade_path = os.path.join(cv2.data.haarcascades, 'haarcascade_frontalface_default.xml')
    cascade = cv2.CascadeClassifier(cascade_path)
    found = cascade.detectMultiScale(gray, scaleFactor=1.15, minNeighbors=5, minSize=(50, 50))
    return [tuple(int(v) for v in box) for box in found]


def normalize(cv2, gray, box):
    x, y, w, h = box
    roi = gray[y:y + h, x:x + w]
    roi = cv2.resize(roi, FACE_SIZE, interpolation=cv2.INTER_AREA)
    return cv2.equalizeHist(roi)


def list_samples(directory):
    if not os.path.isdir(directory):
        return []
    return [f for f in sorted(os.listdir(directory))
            if f.lower().endswith(('.pgm', '.jpg', '.jpeg', '.png'))]


def get_enrolled_mtime(datadir):
    """Get the latest modification time of enrolled faces directory."""
    base = os.path.join(datadir, 'enrolled')
    if not os.path.isdir(base):
        return 0
    latest = 0
    for root, dirs, files in os.walk(base):
        for f in files:
            try:
                mtime = os.path.getmtime(os.path.join(root, f))
                if mtime > latest:
                    latest = mtime
            except OSError:
                pass
    return latest


def load_cached_model(datadir):
    """Load cached LBPH model if it's up to date."""
    cache_path = os.path.join(datadir, CACHE_FILE)
    enrolled_mtime = get_enrolled_mtime(datadir)

    if not os.path.exists(cache_path):
        return None, None, None, 0

    try:
        with open(cache_path, 'rb') as f:
            cache = pickle.load(f)
        # Check if cache is still valid (enrolled dir hasn't changed)
        if cache.get('mtime', 0) >= enrolled_mtime:
            return cache.get('recognizer'), cache.get('labels'), cache.get('names'), enrolled_mtime
    except Exception:
        pass
    return None, None, None, 0


def save_cached_model(datadir, recognizer, labels, names, mtime):
    """Save trained LBPH model to cache."""
    cache_path = os.path.join(datadir, CACHE_FILE)
    try:
        cache = {
            'recognizer': recognizer,
            'labels': labels,
            'names': names,
            'mtime': mtime
        }
        with open(cache_path, 'wb') as f:
            pickle.dump(cache, f)
    except Exception:
        pass  # Cache is optional, ignore errors


def do_enroll(cv2, datadir, name, image_path):
    name = safe_name(name)
    if not name:
        emit({'ok': False, 'error': 'ชื่อว่างหรือมีอักขระต้องห้าม'})
    img = cv2.imread(image_path)
    if img is None:
        emit({'ok': False, 'error': 'อ่านไฟล์ภาพไม่ได้ (ต้องเป็น JPEG/PNG)'})
    gray = cv2.cvtColor(img, cv2.COLOR_BGR2GRAY)
    faces = detect_faces(cv2, gray)
    if not faces:
        emit({'ok': False,
              'error': 'ไม่พบใบหน้าในภาพ — จัดหน้าให้อยู่กลางภาพ มองตรง และมีแสงพอ'})
    box = max(faces, key=lambda b: b[2] * b[3])
    crop = normalize(cv2, gray, box)
    person_dir = os.path.join(datadir, 'enrolled', name)
    os.makedirs(person_dir, exist_ok=True)
    index = len(list_samples(person_dir)) + 1
    saved = os.path.join(person_dir, '%03d.pgm' % index)
    cv2.imwrite(saved, crop)

    # Invalidate cache after successful enrollment
    cache_path = os.path.join(datadir, CACHE_FILE)
    try:
        if os.path.exists(cache_path):
            os.remove(cache_path)
    except Exception:
        pass

    emit({'ok': True, 'name': name, 'saved': os.path.basename(saved),
          'samples': len(list_samples(person_dir)), 'facesInImage': len(faces)})


def load_training(cv2, np, datadir):
    base = os.path.join(datadir, 'enrolled')
    images, labels, names = [], [], []
    if not os.path.isdir(base):
        return images, np.array([], dtype='int32'), names
    for person in sorted(os.listdir(base)):
        person_dir = os.path.join(base, person)
        if not os.path.isdir(person_dir):
            continue
        crops = []
        for filename in list_samples(person_dir):
            crop = cv2.imread(os.path.join(person_dir, filename), cv2.IMREAD_GRAYSCALE)
            if crop is None:
                continue
            crops.append(cv2.resize(crop, FACE_SIZE, interpolation=cv2.INTER_AREA))
        if not crops:
            continue
        label = len(names)
        names.append(person)
        for crop in crops:
            images.append(crop)
            labels.append(label)
    return images, np.array(labels, dtype='int32'), names


def do_match(cv2, np, datadir, image_path, threshold):
    img = cv2.imread(image_path)
    if img is None:
        emit({'ok': False, 'error': 'อ่านไฟล์ภาพไม่ได้ (ภาพอาจถูกตัดขาด)'})
    gray = cv2.cvtColor(img, cv2.COLOR_BGR2GRAY)
    faces = detect_faces(cv2, gray)
    if not faces:
        emit({'ok': True, 'match': False, 'reason': 'ไม่พบใบหน้าในภาพ',
              'faces': 0, 'threshold': threshold})

    # Try to load cached model first
    recognizer, labels, names, mtime = load_cached_model(datadir)

    if recognizer is None:
        # Cache miss - train new model
        images, labels, names = load_training(cv2, np, datadir)
        if not images:
            emit({'ok': True, 'match': False, 'reason': 'ยังไม่ได้ลงทะเบียนใบหน้า',
                  'faces': len(faces), 'enrolled': 0, 'threshold': threshold})

        recognizer = cv2.face.LBPHFaceRecognizer_create(radius=1, neighbors=8, grid_x=8, grid_y=8)
        recognizer.train(images, labels)

        # Save to cache
        save_cached_model(datadir, recognizer, labels, names, mtime)
    else:
        # Cache hit - verify we have names
        if not names:
            emit({'ok': True, 'match': False, 'reason': 'ยังไม่ได้ลงทะเบียนใบหน้า',
                  'faces': len(faces), 'enrolled': 0, 'threshold': threshold})

    best_label, best_dist = -1, float('inf')
    for box in faces:
        probe = normalize(cv2, gray, box)
        label, dist = recognizer.predict(probe)
        dist = float(dist)
        if dist < best_dist:
            best_label, best_dist = int(label), dist

    if best_label < 0:
        emit({'ok': True, 'match': False, 'reason': 'ใบหน้าไม่ตรงกับที่ลงทะเบียน',
              'confidence': round(best_dist, 1), 'threshold': threshold,
              'faces': len(faces), 'enrolled': len(names)})

    matched = best_dist <= threshold
    emit({'ok': True, 'match': matched,
          'name': names[best_label] if matched else None,
          'nearest': names[best_label],
          'confidence': round(best_dist, 1),
          'threshold': threshold,
          'faces': len(faces), 'enrolled': len(names)})


def do_info(datadir):
    base = os.path.join(datadir, 'enrolled')
    people = []
    if os.path.isdir(base):
        for person in sorted(os.listdir(base)):
            count = len(list_samples(os.path.join(base, person)))
            if count:
                people.append({'name': person, 'samples': count})
    emit({'ok': True, 'datadir': datadir, 'people': people, 'total': len(people)})


def do_selftest(cv2, np):
    """ทดสอบท่อ LBPH โดยไม่ต้องมีภาพใบหน้าจริง (ใช้ลายสังเคราะห์ 2 คน)"""
    yy, xx = np.mgrid[0:FACE_SIZE[0], 0:FACE_SIZE[1]].astype('float32')

    def person(k):
        pattern = 128 + 60 * np.sin(xx / (8 + 6 * k)) * np.cos(yy / (10 + 4 * k))
        return np.clip(pattern, 0, 255).astype('uint8')

    def variant(base, seed):
        noise = np.random.RandomState(seed).normal(0, 5, base.shape)
        return np.clip(base.astype('float32') + noise, 0, 255).astype('uint8')

    a, b = person(0), person(1)
    images = [variant(a, 1), variant(a, 2), variant(a, 3),
              variant(b, 4), variant(b, 5), variant(b, 6)]
    labels = np.array([0, 0, 0, 1, 1, 1], dtype='int32')
    recognizer = cv2.face.LBPHFaceRecognizer_create(radius=1, neighbors=8, grid_x=8, grid_y=8)
    recognizer.train(images, labels)
    label_a, dist_a = recognizer.predict(variant(a, 7))
    label_b, dist_b = recognizer.predict(variant(b, 8))
    ok = label_a == 0 and label_b == 1 and dist_a < dist_b
    emit({'ok': bool(ok), 'selfTest': True,
          'labelA': int(label_a), 'distA': round(float(dist_a), 1),
          'labelB': int(label_b), 'distB': round(float(dist_b), 1)})


def print_help():
    print("""face_recog.py — ตัวรู้จำใบหน้า LBPH (OpenCV)
Usage: python3 face_recog.py <command> [options]

Commands:
  enroll <name> <image.jpg>    ลงทะเบียนใบหน้า (crop + save PGM)
  match  <image.jpg>           ตรวจสอบใบหน้าตรงกับที่ลงทะเบียนหรือไม่
  info                           แสดงรายชื่อที่ลงทะเบียนไว้
  selftest                      ทดสอบท่อ LBPH (ไม่ต้องมีภาพจริง)

Options:
  --dir <path>        โฟลเดอร์ข้อมูล (default: ../backend/data/faces)
  --threshold <num>   เกณฑ์ LBPH distance (default: 70, ยิ่งน้อยยิ่งเข้ม)
  --help, -h          แสดงคำอธิบายนี้

Examples:
  python3 face_recog.py enroll "ยายสมศรี" face.jpg
  python3 face_recog.py match face.jpg --threshold 65
  python3 face_recog.py info --dir /custom/path
  python3 face_recog.py selftest
""")


def main(argv):
    if not argv or '--help' in argv or '-h' in argv:
        print_help()
        if not argv:
            sys.exit(2)
        else:
            sys.exit(0)

    datadir = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           '..', 'backend', 'data', 'faces')
    threshold = DEFAULT_THRESHOLD
    positional = []
    i = 0
    while i < len(argv):
        arg = argv[i]
        if arg == '--dir' and i + 1 < len(argv):
            datadir = argv[i + 1]
            i += 2
        elif arg == '--threshold' and i + 1 < len(argv):
            threshold = float(argv[i + 1])
            i += 2
        elif arg == '--help' or arg == '-h':
            print_help()
            sys.exit(0)
        else:
            positional.append(arg)
            i += 1
    datadir = os.path.abspath(datadir)

    if not positional:
        emit({'ok': False, 'error': 'usage: face_recog.py enroll|match|info|selftest'}, 2)

    mode = positional[0]
    if mode == 'selftest':
        cv2, np = load_cv2()
        do_selftest(cv2, np)
    elif mode == 'info':
        do_info(datadir)
    elif mode == 'enroll':
        if len(positional) < 3:
            emit({'ok': False, 'error': 'usage: enroll <ชื่อ> <ภาพ.jpg>'}, 2)
        cv2, _np = load_cv2()
        do_enroll(cv2, datadir, positional[1], positional[2])
    elif mode == 'match':
        if len(positional) < 2:
            emit({'ok': False, 'error': 'usage: match <ภาพ.jpg>'}, 2)
        cv2, np = load_cv2()
        do_match(cv2, np, datadir, positional[1], threshold)
    else:
        emit({'ok': False, 'error': 'ไม่รู้จักโหมด: %s' % mode}, 2)


if __name__ == '__main__':
    main(sys.argv[1:])

