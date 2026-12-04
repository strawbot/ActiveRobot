"""Host for the RAM mini-loader protocol (Robot/io/stm_loader/ramload_proto.h), over a serial port."""
import os, select, struct, time, zlib

def crc16(data, crc=0xFFFF):
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc

PING, ERASE, WRITE, CRC32, BOOT, RESET = 1, 2, 3, 4, 5, 6

class RL:
    def __init__(self, loader):  # loader: stml.Loader (already 8N1 if needed)
        self.l = loader
    def req(self, cmd, payload=b"", timeout=1.0, tries=3):
        body = bytes([cmd]) + struct.pack("<H", len(payload)) + payload
        frame = b"\xA5" + body + struct.pack("<H", crc16(body))
        for t in range(tries):
            self.l.flush(); self.l.tx(frame)
            end = time.time() + timeout; buf = b""
            while time.time() < end:
                buf += self.l.rd(1, 0.05) if len(buf) < 4 else b""
                if len(buf) >= 4 and buf[0] == 0x5A:
                    need = 4 + buf[3] + 2
                    while len(buf) < need and time.time() < end: buf += self.l.rd(need - len(buf), 0.05)
                    if len(buf) >= need:
                        c = struct.unpack("<H", buf[need-2:need])[0]
                        if crc16(buf[1:need-2]) == c and buf[1] == cmd: return buf[2], buf[4:4+buf[3]]
                        break
                elif len(buf) >= 1 and buf[0] != 0x5A: buf = buf[1:]
        raise IOError("no valid reply to cmd %d" % cmd)
    def ok(self, cmd, payload=b"", **k):
        st, pl = self.req(cmd, payload, **k)
        if st: raise IOError("cmd %d status %d" % (cmd, st))
        return pl
