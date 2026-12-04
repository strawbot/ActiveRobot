"""One factory-state -> running-app cycle.
 1. SWD (allowed): nSWBOOT0=1, mass erase, hard reset (PB8 high) -> ROM loader.
 2. Loader only (no SWD): sync, erase, write stub + app, verify, set nSWBOOT0=0 via option write.
 3. Check the app is running on the VCP CLI.
usage: cycle.py [--no-factory]"""
import subprocess, sys, time, os
from stml import Loader
import hw

PORT = hw.G431
CUBE = "/opt/ST/STM32CubeCLT_1.21.0/STM32CubeProgrammer/bin/STM32_Programmer_CLI"
SWD = ["-c", "port=SWD", "sn=003100403335511935383531", "mode=HOTPLUG"]
REPO = "/Users/robchapm/TimbreWorks/Projext/ActiveRobot/board-NucleoG431/"
STUB = open(REPO + "boot_check/boot_check.bin", "rb").read()
APP = open(REPO + "build/NucleoG431_patched.bin", "rb").read()


def unstick():
    subprocess.run(["/opt/homebrew/bin/openocd", "-f", "interface/stlink.cfg", "-c", "adapter serial 003100403335511935383531",
                    "-c", "transport select hla_swd", "-c", "reset_config srst_only srst_nogate connect_assert_srst",
                    "-f", "target/stm32g4x.cfg", "-c", "init; exit"], capture_output=True, timeout=40)


def cube(*a):
    for attempt in range(3):
        try:
            r = subprocess.run([CUBE] + SWD + list(a), capture_output=True, text=True, timeout=40)
            if "DEV_USB_COMM_ERR" not in r.stdout + r.stderr:
                return r.stdout + r.stderr
        except subprocess.TimeoutExpired:
            subprocess.run(["pkill", "-f", "STM32_Programmer_CLI"])
        print("  [swd retry %d: %s]" % (attempt + 1, a[0]))
        unstick()
    raise RuntimeError("SWD step failed: " + a[0])


def factory():
    out = cube("-ob", "nSWBOOT0=1", "nBOOT0=1")
    assert "successfully" in out or "Option Bytes" in out, out[-400:]
    cube("-e", "all")
    cube("-hardRst")
    time.sleep(0.5)


def enter_loader_from_app():
    fd = hw.op(PORT)
    hw.cmd(fd, "", 0.3)
    hw.cmd(fd, "loader", 0.3)
    os.close(fd)
    time.sleep(0.8)


def load():
    t0 = time.time()
    l = Loader(PORT)
    l.sync()
    assert l.get_id() == 0x468
    l.mass_erase()
    l.write(0x08000000, STUB)
    l.write(0x08001800, APP)
    assert l.read(0x08000000, len(STUB)) == STUB, "stub verify"
    got = l.read(0x08001800, len(APP))
    assert got == APP, "app verify at %d" % next(i for i in range(len(APP)) if got[i] != APP[i])
    assert l.read(0x08001000, 64) == b"\xff" * 64, "UPDATE_META not blank"
    # option write: OPTR in raw layout = value, ~value
    ob = bytearray(l.read(0x1FFF7800, 0x40))
    optr = int.from_bytes(ob[0:4], "little")
    assert optr & 0xFF == 0xAA, hex(optr)
    optr &= ~(1 << 26)            # nSWBOOT0 = 0: boot source comes from the nBOOT0 bit
    optr |= (1 << 27)             # nBOOT0 = 1: main flash
    ob[0:4] = optr.to_bytes(4, "little")
    ob[4:8] = (~optr & 0xFFFFFFFF).to_bytes(4, "little")
    t_load = time.time() - t0
    l.write(0x1FFF7800, bytes(ob))   # loader resets itself; no ACK handling after this needed
    return t_load


def check():
    time.sleep(1.5)
    fd = hw.op(PORT)
    hw.cmd(fd, "", 0.3)
    out = hw.cmd(fd, "show-sys", 1.0)
    hw.cmd(fd, "reboot", 0.2)
    time.sleep(1.5)
    out2 = hw.cmd(fd, "show-sys", 1.0)
    os.close(fd)
    return out + "|REBOOT|" + out2


if __name__ == "__main__":
    if "--via-app" in sys.argv:
        try:
            enter_loader_from_app()
        except Exception as e:
            print("RESULT ENTER-FAIL:", e); sys.exit(3)
    elif "--no-factory" not in sys.argv:
        try:
            factory()
        except Exception as e:
            print("RESULT FACTORY-STEP-FAIL (SWD probe):", e); sys.exit(2)
    try:
        tl = load()
        out = check()
    except Exception as e:
        print("RESULT LOADER-FAIL:", e); sys.exit(1)
    a, _, b = out.partition("|REBOOT|"); ok = "ActiveRobot G431" in a and "ActiveRobot G431" in b
    print("load+verify %.1fs; app console: %r" % (tl, out[:60] + '...' + out[-110:]))
    print("RESULT", "OK" if ok else "FAIL")
