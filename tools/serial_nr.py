"""打开串口但不触发复位，发送命令并打印回应。
usage: serial_nr.py COM10 "cmd1" "cmd2" ... [wait=2]
"""
import sys, time, serial
port = sys.argv[1]
cmds = [a for a in sys.argv[2:] if not a.startswith("wait=")]
wait0 = 2.0
for a in sys.argv[2:]:
    if a.startswith("wait="):
        wait0 = float(a[5:])
s = serial.Serial()
s.port = port
s.baudrate = 115200
s.timeout = 0.1
s.dtr = False
s.rts = False
s.open()
def pump(t):
    t0 = time.time()
    while time.time() - t0 < t:
        d = s.read(256)
        if d:
            sys.stdout.write(d.decode("utf-8", "replace"))
            sys.stdout.flush()
pump(wait0)
for c in cmds:
    s.write((c + "\r\n").encode())
    pump(1.2 if c not in ("tdump",) else 3.0)
s.close()
