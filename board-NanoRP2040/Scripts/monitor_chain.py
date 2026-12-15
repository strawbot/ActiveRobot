"""The processing chain mic_monitor.py applies between mic and headphones.
Edit and save while it runs: the monitor reloads this file within a second, the
audio keeps flowing, and the new chain is what you hear. A syntax error or an
exception here keeps the previous chain playing.

build() returns the stages in order; each is a mic_dsp stage (or anything with
process(float32 block) -> block). Comment lines in/out to A/B.
"""
from mic_dsp import *


def build():
    return [
        Gain(0),
        # HighPass(150),            # thin out low rumble
        # PeakEQ(2500, +6, q=1),    # lift the consonant region
        # Shelf(3000, +6),          # brighten everything above 3 kHz
        # Notch(1000, q=20),        # remove a tone
        # Preemphasis(0.9),
        # NoiseGate(-45),
        # Compressor(-30, 4),
        SoftClip(),
    ]
