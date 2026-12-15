#!/usr/bin/env python3
"""Host side of the board's `mic-stream` word (Board/pdm_stream.c): opens the
CLI port, starts the stream and yields the 8 kHz PCM as int16 frames.

Frame on the wire: A5 5A | seq u16 | 128 x int16 | sum u16 (little-endian),
sum = (seq + every sample as uint16) mod 65536. A recognition window's int8
spectrogram arrives as row frames A5 5C | win_seq u16 | row u8 | 20 x int8 | sum
u16, collected into .specs as (win_seq, int8[60,20]). CLI text between frames
goes to .lines as (frames_so_far, text). A seq jump means the board dropped frames; frames() fills the gap with
zeros so the timeline stays true, and counts it in .lost.

    with MicStream() as ms:
        for frame in ms.frames():      # np.int16[128], one every 16 ms
            ...
"""
import os, re, time, select, termios
import numpy as np

PORT = "/dev/cu.usbmodemActiveRobotF101"
FS = 8000
N = 128                       # samples per frame
FRAME = 2 + 2 + N * 2 + 2
SPEC_FRAME = 2 + 2 + 1 + 20 + 2
MARK = re.compile(rb"\xa5[\x5a\x5c]")


class MicStream:
    def __init__(self, port=PORT):
        self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
        a = termios.tcgetattr(self.fd)
        a[0] &= ~(termios.IXON | termios.IXOFF | termios.IXANY | termios.ICRNL | termios.INLCR)
        a[1] &= ~termios.OPOST
        a[3] &= ~(termios.ICANON | termios.ECHO | termios.ISIG | termios.IEXTEN)
        a[6][termios.VMIN] = 0; a[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        self.buf = bytearray()
        self.expect = None    # next seq we expect
        self.lost = 0         # frames the board dropped (seq gaps)
        self.bad = 0          # candidate frames that failed the checksum
        self.frames_ok = 0
        self.text = b""
        self.lines = []       # (audio frames received so far, text line)
        self.specs = []       # (win_seq, int8[rows,20]) complete windows
        self._spec_rows = {}  # win_seq -> {row: int8[20]}

    def __enter__(self):
        self.start(); return self

    def __exit__(self, *exc):
        self.close()

    def _pump(self, timeout):
        r, _, _ = select.select([self.fd], [], [], timeout)
        if r:
            self.buf += os.read(self.fd, 4096)

    def _text(self, raw):
        self.text += raw
        while b"\n" in self.text:
            line, self.text = self.text.split(b"\n", 1)
            line = line.decode(errors="replace").strip()
            if line: self.lines.append((self.frames_ok, line))

    def _parse(self):
        """All complete, valid audio frames currently in the buffer, as (seq, int16[N])."""
        out = []
        while True:
            m = MARK.search(self.buf)
            if not m:
                keep = 1 if self.buf[-1:] == b"\xa5" else 0
                self._text(bytes(self.buf[:len(self.buf) - keep])); del self.buf[:len(self.buf) - keep]
                return out
            i = m.start()
            size = FRAME if self.buf[i + 1] == 0x5A else SPEC_FRAME
            if len(self.buf) - i < size:
                self._text(bytes(self.buf[:i])); del self.buf[:i]; return out
            f = bytes(self.buf[i:i + size])
            if size == FRAME:
                seq = f[2] | (f[3] << 8)
                pcm = np.frombuffer(f[4:4 + 2 * N], dtype="<i2")
                ok = ((seq + int(pcm.astype(np.uint16).sum(dtype=np.uint64))) & 0xFFFF) == (f[-2] | (f[-1] << 8))
            else:
                seq = f[2] | (f[3] << 8)
                ok = ((seq + f[4] + sum(f[5:25])) & 0xFFFF) == (f[-2] | (f[-1] << 8))
            if not ok:
                self.bad += 1
                self._text(bytes(self.buf[:i + 1])); del self.buf[:i + 1]
                continue
            self._text(bytes(self.buf[:i])); del self.buf[:i + size]
            if size == FRAME:
                out.append((seq, pcm.copy()))
            else:
                rows = self._spec_rows.setdefault(seq, {})
                rows[f[4]] = np.frombuffer(f[5:25], dtype=np.int8).copy()
                if len(rows) == 60:
                    self.specs.append((seq, np.array([rows[r] for r in range(60)])))
                    del self._spec_rows[seq]

    def start(self):
        """The board reboots when the port opens; wait, then ask for the stream."""
        t0 = time.time()
        while time.time() - t0 < 3.5:
            self._pump(0.1)
        self.buf.clear()
        for _ in range(20):
            os.write(self.fd, b"mic-stream\r\n")
            t1 = time.time()
            while time.time() - t1 < 0.6:
                self._pump(0.1)
                if b"\xa5\x5a" in self.buf:
                    return
        raise RuntimeError("no audio frames from the board (is the mic-stream firmware flashed?)")

    def frames(self, timeout=2.0):
        """Yield int16[N] frames forever; ends if the board goes quiet for `timeout` s."""
        last = time.time()
        while True:
            self._pump(0.05)
            got = self._parse()
            for seq, pcm in got:
                if self.expect is not None:
                    gap = (seq - self.expect) & 0xFFFF
                    if 0 < gap < 1000:
                        self.lost += gap
                        for _ in range(gap):
                            yield np.zeros(N, dtype=np.int16)
                self.expect = (seq + 1) & 0xFFFF
                self.frames_ok += 1
                last = time.time()
                yield pcm
            if time.time() - last > timeout:
                return

    def close(self):
        try:
            os.write(self.fd, b"mic-stream-stop\r\n")
            time.sleep(0.1)
        except OSError:
            pass
        os.close(self.fd)
