"""Stateful, block-based audio stages for mic_monitor.py. Each stage has
process(x) -> y on float32 blocks (samples in int16 units, fs = 8 kHz) and keeps
its own filter state, so blocks join without clicks. Build chains in
monitor_chain.py.
"""
import numpy as np
from scipy import signal

FS = 8000


class Gain:
    def __init__(self, db):
        self.g = 10 ** (db / 20)
    def process(self, x):
        return x * self.g


class _Sos:
    """Base for biquad-section stages."""
    def _set(self, sos):
        self.sos = sos
        self.zi = np.zeros((sos.shape[0], 2))
    def process(self, x):
        y, self.zi = signal.sosfilt(self.sos, x, zi=self.zi)
        return y


class HighPass(_Sos):
    def __init__(self, fc, order=2): self._set(signal.butter(order, fc, "highpass", fs=FS, output="sos"))

class LowPass(_Sos):
    def __init__(self, fc, order=2): self._set(signal.butter(order, fc, "lowpass", fs=FS, output="sos"))

class BandPass(_Sos):
    def __init__(self, lo, hi, order=2): self._set(signal.butter(order, [lo, hi], "bandpass", fs=FS, output="sos"))

class Notch(_Sos):
    def __init__(self, f0, q=30):
        b, a = signal.iirnotch(f0, q, fs=FS)
        self._set(signal.tf2sos(b, a))

class PeakEQ(_Sos):
    """RBJ peaking EQ: boost/cut `gain_db` around `f0`, width set by q."""
    def __init__(self, f0, gain_db, q=1.0):
        A = 10 ** (gain_db / 40); w = 2 * np.pi * f0 / FS; al = np.sin(w) / (2 * q)
        b = [1 + al * A, -2 * np.cos(w), 1 - al * A]
        a = [1 + al / A, -2 * np.cos(w), 1 - al / A]
        self._set(signal.tf2sos(b, a))

class Shelf(_Sos):
    """RBJ high shelf (`high=True`) or low shelf: `gain_db` above/below `f0`."""
    def __init__(self, f0, gain_db, high=True, slope=1.0):
        A = 10 ** (gain_db / 40); w = 2 * np.pi * f0 / FS; cw, sw = np.cos(w), np.sin(w)
        al = sw / 2 * np.sqrt((A + 1 / A) * (1 / slope - 1) + 2); t = 2 * np.sqrt(A) * al
        if high:
            b = [A * ((A + 1) + (A - 1) * cw + t), -2 * A * ((A - 1) + (A + 1) * cw), A * ((A + 1) + (A - 1) * cw - t)]
            a = [(A + 1) - (A - 1) * cw + t, 2 * ((A - 1) - (A + 1) * cw), (A + 1) - (A - 1) * cw - t]
        else:
            b = [A * ((A + 1) - (A - 1) * cw + t), 2 * A * ((A - 1) - (A + 1) * cw), A * ((A + 1) - (A - 1) * cw - t)]
            a = [(A + 1) + (A - 1) * cw + t, -2 * ((A - 1) + (A + 1) * cw), (A + 1) + (A - 1) * cw - t]
        self._set(signal.tf2sos(b, a))


class Preemphasis(_Sos):
    """y[n] = x[n] - a*x[n-1]: tilts the spectrum up (a ~ 0.95)."""
    def __init__(self, a=0.95): self._set(signal.tf2sos([1, -a], [1]))


class Compressor:
    """Feed-forward compressor: above threshold_db (re full scale) the level
    grows 1/ratio as fast. Attack/release smooth the envelope."""
    def __init__(self, threshold_db=-30, ratio=4, attack_ms=5, release_ms=100, makeup_db=0):
        self.th, self.ratio, self.mk = threshold_db, ratio, 10 ** (makeup_db / 20)
        self.ca = np.exp(-1 / (FS * attack_ms / 1000)); self.cr = np.exp(-1 / (FS * release_ms / 1000))
        self.env = 0.0
    def process(self, x):
        out = np.empty_like(x)
        env = self.env
        for i, v in enumerate(x):
            a = abs(v) / 32768
            c = self.ca if a > env else self.cr
            env = c * env + (1 - c) * a
            db = 20 * np.log10(env + 1e-9)
            over = max(0.0, db - self.th)
            out[i] = v * 10 ** (-(over - over / self.ratio) / 20) * self.mk
        self.env = env
        return out


class NoiseGate:
    """Mutes the signal while its smoothed level is under threshold_db (re full scale)."""
    def __init__(self, threshold_db=-50, attack_ms=2, release_ms=80):
        self.th = threshold_db
        self.ca = np.exp(-1 / (FS * attack_ms / 1000)); self.cr = np.exp(-1 / (FS * release_ms / 1000))
        self.env = 0.0; self.g = 0.0
    def process(self, x):
        out = np.empty_like(x)
        for i, v in enumerate(x):
            a = abs(v) / 32768
            c = self.ca if a > self.env else self.cr
            self.env = c * self.env + (1 - c) * a
            tgt = 1.0 if 20 * np.log10(self.env + 1e-9) > self.th else 0.0
            self.g += 0.01 * (tgt - self.g)
            out[i] = v * self.g
        return out


class SoftClip:
    """tanh limiter so a hot chain can't hurt your ears."""
    def __init__(self, ceiling=20000): self.c = ceiling
    def process(self, x):
        return self.c * np.tanh(x / self.c)
