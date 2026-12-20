#!/usr/bin/env python3
"""hdmi-mode.py [start [60|30]|stop|status]  -  the HDMI mode of the Zybo (run as root on the board).

1080p60 with the CEA timing needs a pixel clock of 148.5 MHz and a serial clock of 742.5 MHz. This is above the
limit of the clock buffer of the -1 device (600 MHz), thus the picture can have dropouts: one build had up to 80 %
black pictures under load, with a correct CRC_OUT. The timing with reduced blanking needs 133.32 MHz (10 % less)
and had none. Each line is 1.3 % longer (2000 pixels at 133.32 MHz), the frame rate is 60.00 Hz.

start 30 sets 1080p30 (CEA timing, 74.25 MHz). A line then has about twice the time of 1080p60 (4,444 and 2,250 core clocks), thus
scenes whose lines are not complete at 60 Hz (FILL_ABORT: features, blend) have a complete picture. The frame rate is limited to 30 Hz.

start: sets the mode (60 if no rate is given) and stays in the background. The mode is active only while the program runs.
start with the other rate changes the mode.
"""
import ctypes
import fcntl
import os
import signal
import struct
import sys
import time

PID = '/run/sgpu-hdmi-mode.pid'
PHSYNC, PVSYNC, NVSYNC, PREFERRED = 0x1, 0x4, 0x8, 0x48
# clock in kHz, hdisplay, hsync start, hsync end, htotal, vdisplay, vsync start, vsync end, vtotal
MODES = {
    '60': ((133320, 1920, 1928, 1960, 2000, 1080, 1097, 1105, 1111), PHSYNC | NVSYNC, b'1080p60-rb'),
    '30': ((74250, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125), PHSYNC | PVSYNC, b'1080p30'),
}


def ioctl(fd, nr, buf):
    fcntl.ioctl(fd, 3 << 30 | len(buf) << 16 | ord('d') << 8 | nr, buf)


def set_mode(rate):
    mode_t, flags, name = MODES[rate]
    fd = os.open('/dev/dri/card0', os.O_RDWR)
    res = struct.Struct('<QQQQ8I')
    buf = bytearray(res.pack(*[0] * 12))
    ioctl(fd, 0xA0, buf)                                   # GETRESOURCES: the numbers
    n = res.unpack(buf)
    crtcs, conns, encs = ((ctypes.c_uint32 * max(1, k))() for k in n[5:8])
    buf = bytearray(res.pack(0, *[ctypes.addressof(x) for x in (crtcs, conns, encs)], 0, *n[5:8], 0, 0, 0, 0))
    ioctl(fd, 0xA0, buf)
    w, h = mode_t[1], mode_t[5]
    buf = bytearray(struct.pack('<6IQ', h, w, 32, 0, 0, 0, 0))
    ioctl(fd, 0xB2, buf)                                   # CREATE_DUMB: a black frame buffer
    handle, pitch = struct.unpack('<6IQ', buf)[4:6]
    buf = bytearray(struct.pack('<7I', 0, w, h, pitch, 32, 24, handle))
    ioctl(fd, 0xAE, buf)                                   # ADDFB
    fb = struct.unpack('<7I', buf)[0]
    conn = (ctypes.c_uint32 * 1)(conns[0])
    mode = struct.pack('<I10H3I32s', *mode_t[:5], 0, *mode_t[5:], 0, int(rate), flags, PREFERRED, name)
    buf = bytearray(struct.pack('<Q7I', ctypes.addressof(conn), 1, crtcs[0], fb, 0, 0, 0, 1) + mode)
    ioctl(fd, 0xA2, buf)                                   # SETCRTC


def running():
    """the process of the active mode and its rate, or 0, ''"""
    try:
        pid, rate = (open(PID).read().split() + ['60'])[:2]
        pid = int(pid)
        with open('/proc/%d/cmdline' % pid) as f:
            return (pid, rate) if 'hdmi-mode' in f.read() else (0, '')
    except (OSError, ValueError):
        return 0, ''


def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else 'start'
    pid, active = running()
    rate = sys.argv[2] if len(sys.argv) > 2 else '60'
    if rate not in MODES:
        print('the rate is 60 or 30')
        return 2
    if cmd == 'status':
        print('active, %s Hz' % active if pid else 'not active')
        return 0 if pid else 1
    if cmd == 'stop':
        if pid:
            os.kill(pid, signal.SIGTERM)
        return 0
    if pid and active == rate:
        print('already active')
        return 0
    if pid:
        os.kill(pid, signal.SIGTERM)
        while os.path.exists('/proc/%d' % pid):
            time.sleep(.05)
    r, w = os.pipe()
    if os.fork():
        os.close(w)
        msg = os.read(r, 200).decode()
        print(msg)
        return 0 if msg == 'mode set' else 1
    os.setsid()
    try:
        set_mode(rate)
    except OSError as e:
        os.write(w, str(e).encode())
        os._exit(1)
    with open(PID, 'w') as f:
        f.write('%d %s\n' % (os.getpid(), rate))
    os.write(w, b'mode set')
    os.close(w)
    null = os.open('/dev/null', os.O_RDWR)
    for k in range(3):
        os.dup2(null, k)
    while True:
        time.sleep(3600)


if __name__ == '__main__':
    sys.exit(main())
