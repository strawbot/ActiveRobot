"""Minimal AN3155 (USART) client for the STM32 ROM bootloader. Host-side prototype."""
import os, select, termios, time

ACK, NACK = 0x79, 0x1F


class Loader:
    def __init__(self, port, baud=termios.B115200):
        self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        a = termios.tcgetattr(self.fd)
        a[0] = 0; a[1] = 0
        a[2] = termios.CS8 | termios.PARENB | termios.CREAD | termios.CLOCAL
        a[3] = 0; a[4] = a[5] = baud
        termios.tcsetattr(self.fd, termios.TCSANOW, a)

    def set_8n1(self):
        a = termios.tcgetattr(self.fd)
        a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        termios.tcsetattr(self.fd, termios.TCSANOW, a)

    def flush(self):
        termios.tcflush(self.fd, termios.TCIOFLUSH)

    def rd(self, n, timeout=1.0):
        out = b""
        end = time.time() + timeout
        while len(out) < n and time.time() < end:
            r, _, _ = select.select([self.fd], [], [], 0.05)
            if r:
                try:
                    out += os.read(self.fd, n - len(out))
                except BlockingIOError:
                    pass
        return out

    def ack(self, timeout=1.0, what=""):
        b = self.rd(1, timeout)
        if b != bytes([ACK]):
            raise IOError("no ACK (%s): %s" % (what, b.hex() or "timeout"))

    def tx(self, b):
        os.write(self.fd, bytes(b))

    @staticmethod
    def x(b):
        c = 0
        for v in b:
            c ^= v
        return c

    def sync(self):
        self.flush()
        self.tx([0x7F])
        self.ack(1.0, "sync")

    def cmd(self, c, timeout=1.0):
        self.tx([c, c ^ 0xFF])
        self.ack(timeout, "cmd %02x" % c)

    def get_id(self):
        self.cmd(0x02)
        n = self.rd(1)[0]
        d = self.rd(n + 1)
        self.ack(1.0, "get_id end")
        return int.from_bytes(d, "big")

    def addr(self, a):
        b = a.to_bytes(4, "big")
        self.tx(b + bytes([self.x(b)]))
        self.ack(1.0, "addr %08x" % a)

    def read(self, a, n):
        out = b""
        while n:
            k = min(n, 256)
            self.cmd(0x11)
            self.addr(a)
            self.tx([k - 1, (k - 1) ^ 0xFF])
            self.ack(1.0, "read count")
            out += self.rd(k)
            a += k; n -= k
        return out

    def mass_erase(self):
        self.cmd(0x44)
        self.tx([0xFF, 0xFF, 0x00])
        self.ack(20.0, "mass erase")

    def write(self, a, data):
        data = bytes(data)
        if len(data) % 4:
            data += b"\xFF" * (4 - len(data) % 4)
        for off in range(0, len(data), 256):
            chunk = data[off:off + 256]
            self.cmd(0x31)
            self.addr(a + off)
            p = bytes([len(chunk) - 1]) + chunk
            self.tx(p + bytes([self.x(p)]))
            self.ack(2.0, "write %08x" % (a + off))
