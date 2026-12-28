"""Sync the fish_box clock from this PC over the serial console.

Usage:
    python tools/time_sync.py [COM10]

Sends `time set <pc epoch>` (UTC seconds) then `time` to read it back.
Opens the port with dtr/rts de-asserted so the board is not reset.
"""
import sys
import time

import serial

port = sys.argv[1] if len(sys.argv) > 1 else "COM10"

s = serial.Serial()
s.port = port
s.baudrate = 115200
s.timeout = 0.1
s.dtr = False
s.rts = False
s.open()


def pump(sec):
    t0 = time.time()
    out = ""
    while time.time() - t0 < sec:
        d = s.read(512)
        if d:
            out += d.decode("utf-8", "replace")
    return out


try:
    time.sleep(0.2)
    s.reset_input_buffer()
    epoch = int(time.time())
    s.write(("time set %d\r\n" % epoch).encode())
    time.sleep(0.4)
    resp = pump(0.8)
    s.write(b"time\r\n")
    resp += pump(0.8)
    print(resp.strip())
    local = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(epoch))
    ok = ("%02d:%02d:%02d" % (time.localtime(epoch).tm_hour, time.localtime(epoch).tm_min,
                              time.localtime(epoch).tm_sec)) in resp
    print("pc epoch=%d local=%s -> %s" % (epoch, local, "OK" if ok else "CHECK RESPONSE"))
finally:
    s.close()
