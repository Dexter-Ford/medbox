#!/usr/bin/env python3
"""จับ serial จาก ESP8266 แบบไม่ต้องใช้ pyserial (stdlib only)

ใช้: python3 serial_cap.py <port> <baud> <seconds> [outfile]
 - toggles RTS เพื่อ hard-reset บอร์ด (NodeMCU/FTDI auto-reset)
 - พิมพ์ทุกอย่างที่ได้ลง outfile (default: /home/dexter/serial_cap.log)
"""
import os, sys, time, termios, fcntl, struct

TIOCMGET = 0x5415
TIOCMSET = 0x5418
TIOCM_DTR = 0x002
TIOCM_RTS = 0x004

BAUDS = {
    9600: termios.B9600, 19200: termios.B19200, 38400: termios.B38400,
    57600: termios.B57600, 115200: termios.B115200, 230400: termios.B230400,
}


def open_port(port, baud):
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    iflag, oflag, cflag, lflag, _is, _os, cc = termios.tcgetattr(fd)
    cflag = termios.CS8 | termios.CREAD | termios.CLOCAL
    cc = list(cc)
    cc[termios.VMIN] = 0
    cc[termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW,
                      [0, 0, cflag, 0, BAUDS[baud], BAUDS[baud], cc])
    termios.tcflush(fd, termios.TCIOFLUSH)
    return fd


def set_lines(fd, dtr, rts):
    status = struct.unpack("i", fcntl.ioctl(fd, TIOCMGET, struct.pack("i", 0)))[0]
    status &= ~(TIOCM_DTR | TIOCM_RTS)
    if dtr:
        status |= TIOCM_DTR
    if rts:
        status |= TIOCM_RTS
    fcntl.ioctl(fd, TIOCMSET, struct.pack("i", status))


def pulse_reset(fd, dtr_level):
    """ดึง EN(RTS) ต่ำแล้วปล่อย = รีเซ็ต; คง DTR ตาม dtr_level (คุม GPIO0)"""
    set_lines(fd, dtr=dtr_level, rts=False)
    time.sleep(0.15)
    set_lines(fd, dtr=dtr_level, rts=True)
    time.sleep(0.25)
    set_lines(fd, dtr=dtr_level, rts=False)


def read_for(fd, f, secs, needle=b"MedBox"):
    """อ่านจนครบ secs หรือเจอ needle -> คืน (bytes ที่อ่านได้, เจอ needle ไหม)"""
    got = 0
    found = False
    end = time.time() + secs
    while time.time() < end:
        try:
            data = os.read(fd, 4096)
        except OSError:
            data = b""
        if data:
            f.write(data)
            f.flush()
            got += len(data)
            if needle and needle in data:
                found = True
        else:
            time.sleep(0.05)
    return got, found


def main():
    port = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyUSB0"
    baud = int(sys.argv[2]) if len(sys.argv) > 2 else 115200
    secs = float(sys.argv[3]) if len(sys.argv) > 3 else 45
    out = sys.argv[4] if len(sys.argv) > 4 else "/home/dexter/serial_cap.log"

    fd = open_port(port, baud)
    with open(out, "wb") as f:
        # ลองทั้ง 2 ขั้วของ DTR เพราะโมดูล FTDI บางตัวกลับขั้ว
        for dtr_level in (False, True):
            termios.tcflush(fd, termios.TCIFLUSH)
            pulse_reset(fd, dtr_level)
            got, found = read_for(fd, f, min(8, secs))
            print("dtr=%s -> อ่านได้ %d ไบต์, เจอ banner: %s"
                  % (dtr_level, got, found), flush=True)
            if got > 20:
                read_for(fd, f, max(0, secs - 8))
                break
    os.close(fd)
    print("saved ->", out)


if __name__ == "__main__":
    main()
