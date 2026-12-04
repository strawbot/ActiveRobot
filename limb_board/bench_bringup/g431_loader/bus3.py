"""Bus load cycle. --factory: SWD (erase, verify blank, reset into the loader). default: node app's `loader` word (no SWD).
Then the Nano's ldr-go over the analog bus (blind, paced), then check the node app is running."""
import sys, time, re, subprocess
from hw import *
CUBE = "/opt/ST/STM32CubeCLT_1.21.0/STM32CubeProgrammer/bin/STM32_Programmer_CLI"
SWD = ["-c", "port=SWD", "sn=003100403335511935383531", "mode=HOTPLUG"]

def cube(*a, to=40):
    for k in range(3):
        try:
            r = subprocess.run([CUBE] + SWD + list(a), capture_output=True, text=True, timeout=to)
            o = r.stdout + r.stderr
            if "DEV_USB_COMM_ERR" not in o: return o
        except subprocess.TimeoutExpired:
            subprocess.run(["pkill", "-f", "STM32_Programmer_CLI"])
    raise RuntimeError("SWD failed " + a[0])

g = op(G431); n = op(NANO)
cmd(g, "", 0.3); cmd(n, "", 0.3); cmd(n, "2 limb-mode", 0.4)
def pings(k): return sum("ok" in cmd(n, "limb-ping", 1.0) for _ in range(k))

if "--factory" in sys.argv:
    try:
        cube("-ob", "nSWBOOT0=0", "nBOOT0=0"); cube("-e", "all")
        cube("-u", "0x08000000", "4096", "b0.bin"); cube("-u", "0x08001800", "4096", "b1.bin")
        blank = open("b0.bin", "rb").read() == b"\xff" * 4096 and open("b1.bin", "rb").read() == b"\xff" * 4096
        if not blank: print("RESULT FACTORY-NOT-BLANK"); sys.exit(2)
        cube("-hardRst"); time.sleep(1.0)
    except Exception as e:
        print("RESULT SWD-FAIL", e); sys.exit(2)
else:
    base = pings(5)
    if base < 4: print("RESULT BASELINE-FAIL %d/5" % base); sys.exit(3)
    cmd(g, "loader", 0.5); time.sleep(1.0)

r = cmd(n, "ldr2-go", 0.8)
if "stage 1" not in r: print("RESULT LDR-START-FAIL", r.strip()[:100]); sys.exit(4)
t0 = time.time(); fin = ""
while time.time() - t0 < 150:
    time.sleep(2); o = cmd(n, "", 0.2); fin += o
    if "ldr2: done" in o or "ldr2: FAILED" in o: break
tl = time.time() - t0
time.sleep(3.0)
ok = pings(10)
so = cmd(g, "show-sys", 0.8); m = re.search(r"uptime:\s+(\d+)", so); up = int(m.group(1)) if m else -1
print(fin.replace("\n"," ").strip()[-200:]); print("%s load %.0fs pings %d/10 node uptime %ds" % ("factory" if "--factory" in sys.argv else "via-app", tl, ok, up))
print("RESULT", "OK" if ok >= 9 and 0 <= up < 60 else "FAIL")
