#!/usr/bin/env python3
"""Run the board's real frontend + window gate (src/voice_frontend.c, compiled on this machine) over recorded
8 kHz streams and report how many windows the gate hands on vs drops.

    gate_check.py                    word streams (live_out/stream_*.raw: prompted words) vs quiet-watch streams
    gate_check.py A.raw B.raw ...    any streams; reports each one

Words should pass (>=99%); quiet-watch windows are false triggers and should be dropped. No TensorFlow needed.
"""
import sys, os, glob, subprocess, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "..", "src")
HARNESS = r"""
#include <stdio.h>
#include <stdlib.h>
#include "voice_frontend.h"
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"); int skip = atoi(argv[2]);
    static voice_frontend_t fe; voice_frontend_init(&fe); fe.gate_off = atoi(argv[3]);
    static int8_t spec[VOICE_NUM_FRAMES][VOICE_NUM_MELS]; int16_t blk[VOICE_HOP_SIZE]; long n = 0, windows = 0;
    while (fread(blk, 2, VOICE_HOP_SIZE, f) == VOICE_HOP_SIZE) { n += VOICE_HOP_SIZE; if (n > skip && voice_frontend_push_samples(&fe, blk, spec)) { windows++; if (argc > 4) printf("W %ld\n", n); } }
    printf("%ld %u %u\n", windows, fe.windows_passed, fe.windows_gated);
    return 0;
}
"""


def build(tmp):
    open(os.path.join(tmp, "h.c"), "w").write(HARNESS)
    exe = os.path.join(tmp, "h")
    subprocess.check_call(["cc", "-O1", "-I", SRC, "-o", exe, os.path.join(tmp, "h.c"), os.path.join(SRC, "voice_frontend.c")])
    return exe


def run(exe, path, gate_off, skip=8 * 8000):
    return [int(v) for v in subprocess.check_output([exe, path, str(skip), str(int(gate_off))]).decode().split()]


def main():
    words = sys.argv[1:] or sorted(glob.glob(os.path.join(HERE, "live_out", "stream_*.raw")))
    quiet = [] if sys.argv[1:] else sorted(glob.glob(os.path.join(HERE, "live_out", "quiet_stream_*.raw")))
    with tempfile.TemporaryDirectory() as tmp:
        exe = build(tmp)
        for label, files in (("word streams", words), ("quiet-watch streams (every window is a false trigger)", quiet)):
            tot_off = tot_on = 0
            for p in files:
                off, on = run(exe, p, True)[0], run(exe, p, False)[0]
                tot_off += off; tot_on += on
                print(f"  {os.path.basename(p):36s} windows: gate off {off:4d}   gate on {on:4d}")
            if files:
                print(f"{label}: {tot_on}/{tot_off} windows pass the gate ({tot_on / max(tot_off, 1):.0%}), {tot_off - tot_on} dropped\n")


if __name__ == "__main__":
    main()
