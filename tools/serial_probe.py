"""COM port helper (IDF venv python + pyserial).

Usage: python tools/serial_probe.py COM10 <seconds> [--no-reset] [cmd ...]
  - default: pulse reset, then capture <seconds>, then send each cmd (waits 1.5s each)
  - --no-reset: open port as-is (no reset pulse)
"""
import sys, time, serial

args = sys.argv[1:]
no_reset = "--no-reset" in args
args = [a for a in args if a != "--no-reset"]
port = args[0] if len(args) > 0 else "COM10"
dur = float(args[1]) if len(args) > 1 else 8.0
cmds = args[2:]

s = serial.Serial()
s.port = port
s.baudrate = 115200
s.timeout = 0.1
if not no_reset:
    s.dtr = False
    s.rts = True
s.open()
if not no_reset:
    time.sleep(0.3)
    s.rts = False


def pump(t):
    t0 = time.time()
    while time.time() - t0 < t:
        d = s.read(256)
        if d:
            sys.stdout.write(d.decode("utf-8", "replace"))
            sys.stdout.flush()


pump(dur)
for c in cmds:
    s.write((c + "\r\n").encode())
    pump(1.5)
s.close()
