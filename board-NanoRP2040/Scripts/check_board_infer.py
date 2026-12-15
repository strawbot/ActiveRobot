#!/usr/bin/env python3
"""Does the board's C inference (src/voice_infer.c) give the same answers as the
TFLite INT8 model it was exported from? Compiles voice_infer.c on this machine
against a header exported from <model>.tflite and runs real-clip features
through both.

usage: check_board_infer.py [model.tflite]     (default: voice_model.tflite next to this script)
Exits 1 if any window disagrees. Run it after every export, before flashing:
the first version of voice_infer.c padded its stride-2 conv wrongly and this
check would have shown 93/247 agreement instead of 247/247.
"""
import sys, os, glob, subprocess, tempfile
import numpy as np
import tensorflow as tf
import train_and_export_voice as T
from device_features import features_float

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "..", "src")
HARNESS = r"""
#include <stdio.h>
#include <stdlib.h>
#include "voice_infer.h"
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"); int n = atoi(argv[2]);
    static int8_t spec[VOICE_NUM_FRAMES][VOICE_NUM_MELS];
    for (int i = 0; i < n; i++) {
        if (fread(spec, 1, sizeof spec, f) != sizeof spec) return 1;
        int32_t sc; printf("%d\n", (int)voice_infer_run(spec, &sc));
    }
    return 0;
}
"""


def main():
    model = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "voice_model.tflite")
    tfl = open(model, "rb").read()
    X = []
    for d in ("real_recordings_curated", "real_recordings_live"):
        for p in sorted(glob.glob(os.path.join(HERE, d, "rec_*.raw"))):
            X.append(T.clip_to_window(np.fromfile(p, dtype="<i2"), 7))
    feats = features_float(np.array(X))
    ref = T.int8_predict(tfl, feats)
    with tempfile.TemporaryDirectory() as tmp:
        T.export_to_c_header(tfl, os.path.join(tmp, "voice_model_weights.h"))
        for f in ("voice_infer.c", "voice_infer.h"):
            open(os.path.join(tmp, f), "w").write(open(os.path.join(SRC, f)).read())
        open(os.path.join(tmp, "h.c"), "w").write(HARNESS)
        feats.astype(np.int8)[..., 0].tofile(os.path.join(tmp, "feats.i8"))
        subprocess.check_call(["cc", "-O1", "-I", tmp, "-o", os.path.join(tmp, "h"), os.path.join(tmp, "h.c"), os.path.join(tmp, "voice_infer.c")])
        out = subprocess.check_output([os.path.join(tmp, "h"), os.path.join(tmp, "feats.i8"), str(len(feats))]).decode().split()
    board = np.array([int(v) for v in out])
    agree = int(np.sum(board == ref))
    print(f"board C vs TFLite INT8: agree {agree}/{len(ref)} windows")
    sys.exit(0 if agree == len(ref) else 1)


if __name__ == "__main__":
    main()
