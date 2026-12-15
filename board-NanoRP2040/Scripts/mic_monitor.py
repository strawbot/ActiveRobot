#!/usr/bin/env python3
"""Live headphone monitor: board mic -> mic-stream -> monitor_chain.py -> headphones.

usage: mic_monitor.py [--record out.wav] [--dry]
  --record  also write the processed audio (8 kHz mono WAV)
  --dry     bypass the chain (hear the raw stream)
Ctrl-C stops. Edit monitor_chain.py while it runs to change the processing.

Playback: `sounddevice` if installed (lower latency), else an `ffplay` pipe.
The stream is 8 kHz; it is upsampled x6 to 48 kHz for the sound card.
"""
import os, sys, time, subprocess, importlib.util, wave
import numpy as np
from scipy import signal
from mic_stream import MicStream, FS

HERE = os.path.dirname(os.path.abspath(__file__))
CHAIN = os.path.join(HERE, "monitor_chain.py")
UP = 6
OUT_FS = FS * UP


class Upsampler:
    """x6 zero-stuff + stateful anti-image lowpass (blocks join cleanly)."""
    def __init__(self):
        self.sos = signal.butter(6, 3800, "lowpass", fs=OUT_FS, output="sos")
        self.zi = np.zeros((self.sos.shape[0], 2))
    def process(self, x):
        up = np.zeros(len(x) * UP); up[::UP] = x * UP
        y, self.zi = signal.sosfilt(self.sos, up, zi=self.zi)
        return y


def load_chain():
    spec = importlib.util.spec_from_file_location("monitor_chain", CHAIN)
    mod = importlib.util.module_from_spec(spec); spec.loader.exec_module(mod)
    return mod.build()


class Sink:
    """Plays int16 mono blocks at OUT_FS."""
    def __init__(self):
        try:
            import sounddevice as sd
            self.s = sd.RawOutputStream(samplerate=OUT_FS, channels=1, dtype="int16", latency="low")
            self.s.start(); self.name = "sounddevice"; self.p = None
        except ImportError:
            self.p = subprocess.Popen(
                ["ffplay", "-nodisp", "-loglevel", "quiet", "-fflags", "nobuffer", "-flags", "low_delay",
                 "-f", "s16le", "-ar", str(OUT_FS), "-ch_layout", "mono", "-i", "-"],
                stdin=subprocess.PIPE)
            self.name = "ffplay (pip install sounddevice for lower latency)"
    def write(self, x):
        b = x.astype("<i2").tobytes()
        if self.p: self.p.stdin.write(b)
        else: self.s.write(b)
    def close(self):
        if self.p: self.p.stdin.close(); self.p.wait(timeout=3)
        else: self.s.stop(); self.s.close()


def main():
    rec = sys.argv[sys.argv.index("--record") + 1] if "--record" in sys.argv else None
    dry = "--dry" in sys.argv
    wav = None
    if rec:
        wav = wave.open(rec, "wb"); wav.setnchannels(1); wav.setsampwidth(2); wav.setframerate(FS)
    chain, mtime, chain_err = [], 0, ""
    up, sink = Upsampler(), Sink()
    print(f"[monitor] output: {sink.name}; starting stream (board reboots on open, ~4 s)...", flush=True)
    t_print, n, peak, ssq = time.time(), 0, 0.0, 0.0
    try:
        with MicStream() as ms:
            print("[monitor] live. Edit monitor_chain.py to change the sound. Ctrl-C to stop.", flush=True)
            for fr in ms.frames():
                if os.path.getmtime(CHAIN) != mtime:
                    mtime = os.path.getmtime(CHAIN)
                    try: chain, chain_err = load_chain(), ""
                    except Exception as e: chain_err = f"chain error, keeping old: {e}"
                x = fr.astype(np.float64)
                if not dry:
                    for st in chain: x = st.process(x)
                x = np.clip(x, -32768, 32767)
                sink.write(up.process(x))
                if wav: wav.writeframes(x.astype("<i2").tobytes())
                n += len(x); peak = max(peak, float(np.abs(x).max())); ssq += float((x ** 2).sum())
                if time.time() - t_print > 0.5:
                    rms = (ssq / max(n, 1)) ** 0.5
                    db = lambda v: 20 * np.log10(v / 32768 + 1e-9)
                    print(f"\r[monitor] rms {db(rms):6.1f} dBFS  peak {db(peak):6.1f}  stages {len(chain)}  "
                          f"lost {ms.lost}  {chain_err}\033[K", end="", flush=True)
                    t_print, n, peak, ssq = time.time(), 0, 0.0, 0.0
            print("\n[monitor] stream ended (board stopped sending)")
    except KeyboardInterrupt:
        print("\n[monitor] stopped")
    finally:
        sink.close()
        if wav: wav.close()


if __name__ == "__main__":
    main()
