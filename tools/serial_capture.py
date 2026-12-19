import os
import sys
import time

import serial

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

port = sys.argv[1] if len(sys.argv) > 1 else "COM3"
dur = float(sys.argv[2]) if len(sys.argv) > 2 else 90.0

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
log_path = os.path.join(root, "_serial.log")

s = serial.Serial(port, 115200, timeout=0.3)
try:
    # 复位到正常运行模式: RTS 拉低 EN, DTR 保持高 (GPIO0 不进下载模式)
    s.setDTR(False)
    s.setRTS(True)
    time.sleep(0.15)
    s.setRTS(False)
    time.sleep(0.05)
except Exception as e:
    print("[reset err] %s" % e)

t0 = time.time()
with open(log_path, "wb") as out:
    while time.time() - t0 < dur:
        try:
            d = s.read(4096)
        except Exception as e:
            print("[read err] %s" % e)
            break
        if d:
            out.write(d)
            out.flush()
            sys.stdout.write(d.decode("utf-8", "replace"))
            sys.stdout.flush()
s.close()
print("\n[capture %ds -> %s]" % (dur, log_path))
