import sys, time, struct, zlib, os
from stml import Loader
from rlc import *
import hw
REPO="/Users/robchapm/TimbreWorks/Projext/ActiveRobot/board-NucleoG431/"
stub=open(REPO+"ramload/ramload_vcp.bin","rb").read()
BOOT=open(REPO+"boot_check/boot_check.bin","rb").read()
APP=open(REPO+"build/NucleoG431_patched.bin","rb").read()
t0=time.time()
l=Loader(hw.G431); l.sync()
l.write(0x20004000, stub); l.cmd(0x21); l.addr(0x20004000)
time.sleep(0.2); l.set_8n1(); l.flush()
rl=RL(l)
print("PING", rl.ok(PING).hex())
def erase(a,n): rl.ok(ERASE, struct.pack("<IB",a,n), timeout=5.0)
def write(a,data):
    data=bytes(data)+b"\xff"*((-len(data))%8)
    for off in range(0,len(data),256):
        rl.ok(WRITE, struct.pack("<I",a+off)+data[off:off+256], timeout=1.0)
erase(0x08000000, 32)
print("erased %.1fs"%(time.time()-t0))
write(0x08000000, BOOT); write(0x08001800, APP)
for a,d in ((0x08000000,BOOT),(0x08001800,APP)):
    c=struct.unpack("<I",rl.ok(CRC32,struct.pack("<II",a,len(d))))[0]
    print("crc %08x want %08x"%(c,zlib.crc32(d)&0xffffffff))
    assert c==zlib.crc32(d)&0xffffffff
rl.ok(5)
print("boot sent %.1fs"%(time.time()-t0))
l.flush(); os.close(l.fd)
time.sleep(1.5)
fd=hw.op(hw.G431); hw.cmd(fd,"",0.3); print(hw.cmd(fd,"show-sys",1.0)[:200])
