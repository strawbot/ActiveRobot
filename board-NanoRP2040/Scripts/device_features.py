"""Bit-exact numpy model of src/voice_frontend.c's feature pipeline, so the
trainer can learn from the numbers the board really hands its model (its
quiet-signal quantization noise, truncating shifts and polynomial twiddles all
included) instead of an idealised float log-mel.

    features(pcm_int16 [B, >=7808]) -> float32 [B, 60, 20, 1]   (int8 values)

Frame t covers samples [t*128, t*128+256): the board's previous hop plus the
current one, Hann-windowed in Q15, 256-point Q15 FFT with 1/2 scaling per
stage, |re|+|im|, 20-bin Q15 mel bank, fast_log_q16, per-frame mean
subtraction, >>10, clip to int8. voice_features supplies the same Hann/mel
tables the trainer exports to the board.
"""
import numpy as np
from voice_features import FFT_SIZE, HOP_SIZE, NUM_FRAMES, NUM_MEL_BINS, HANN_WIN, MEL_FBANK

HANN_Q15 = np.round(HANN_WIN * 32767).astype(np.int32)
MEL_Q15 = np.round(MEL_FBANK * 32767).astype(np.uint16).astype(np.int64)      # [20, 129]


def _twiddles():
    """init_fft_tables(): 3-term Taylor sin/cos in double, truncated to Q15."""
    i = np.arange(FFT_SIZE // 2)
    x = 2 * np.pi * i / FFT_SIZE
    x = np.where(x > np.pi, x - 2 * np.pi, x)
    x2 = x * x
    c = 1.0 - x2 * (0.5 - x2 * (0.0416666667 - x2 * 0.0013888889))
    s = x * (1.0 - x2 * (0.1666666667 - x2 * (0.0083333333 - x2 * 0.0001984127)))
    c = np.clip(c, -1.0, 1.0); s = np.clip(s, -1.0, 1.0)
    return np.trunc(c * 32767.0).astype(np.int32), np.trunc(s * 32767.0).astype(np.int32)


COS, SIN = _twiddles()


def _bitrev():
    n = FFT_SIZE
    bits = n.bit_length() - 1
    return np.array([int(format(i, f"0{bits}b")[::-1], 2) for i in range(n)])


BITREV = _bitrev()


def _fft(re, im):
    """In-place-style Q15 FFT over axis 1 of int32 [F, 256] arrays (values stay in int16 range)."""
    re = re[:, BITREV]; im = im[:, BITREV]
    F = re.shape[0]
    length = 2
    while length <= FFT_SIZE:
        half = length // 2
        step = FFT_SIZE // length
        wr = COS[np.arange(half) * step][None, None, :]
        wi = -SIN[np.arange(half) * step][None, None, :]
        re = re.reshape(F, FFT_SIZE // length, length)
        im = im.reshape(F, FFT_SIZE // length, length)
        xr, xi = re[:, :, half:], im[:, :, half:]
        tr = (wr * xr - wi * xi) >> 15
        ti = (wr * xi + wi * xr) >> 15
        ur, ui = re[:, :, :half], im[:, :, :half]
        re = np.concatenate([(ur + tr) >> 1, (ur - tr) >> 1], axis=2)
        im = np.concatenate([(ui + ti) >> 1, (ui - ti) >> 1], axis=2)
        length *= 2
    return re.reshape(F, FFT_SIZE), im.reshape(F, FFT_SIZE)


def _fast_log_q16(x):
    """x: int64 >= 1. Mirrors fast_log_q16()."""
    x = x.astype(np.int64)
    exp = np.floor(np.log2(x)).astype(np.int64)
    exp = np.where((1 << (exp + 1)) <= x, exp + 1, exp)          # guard float rounding
    exp = np.where((1 << exp) > x, exp - 1, exp)
    mant = np.where(exp >= 15, x >> np.maximum(exp - 15, 0), x << np.maximum(15 - exp, 0))
    f = mant - 32768
    ln_mant = f - ((f * f) >> 16)
    return (exp - 15) * 45426 + (ln_mant << 1)


def frames_to_spec(pcm_frames):
    """pcm_frames: int [F, 256] (prev hop + current hop) -> int8-valued int [F, 20]."""
    p = pcm_frames.astype(np.int64)
    real = ((p * HANN_Q15[None, :]) >> 15).astype(np.int32)
    imag = np.zeros_like(real)
    re, im = _fft(real, imag)
    mag = (np.abs(re) + np.abs(im))[:, :FFT_SIZE // 2 + 1].astype(np.int64)    # uint16 in C; < 65536 here
    acc = (mag @ MEL_Q15.T) & 0xFFFFFFFF                                       # uint32 accumulate
    logm = _fast_log_q16((acc >> 10) + 1)
    s = logm.sum(axis=1)
    mean = np.where(s >= 0, s // NUM_MEL_BINS, -((-s) // NUM_MEL_BINS))        # C int division
    return np.clip((logm - mean[:, None]) >> 10, -128, 127)


def features(pcm, chunk=64):
    """pcm: int16-valued [B, >= 7808] -> float32 [B, 60, 20, 1]."""
    pcm = np.asarray(pcm)
    B = len(pcm)
    out = np.zeros((B, NUM_FRAMES, NUM_MEL_BINS), np.float32)
    idx = np.arange(NUM_FRAMES)[:, None] * HOP_SIZE + np.arange(FFT_SIZE)[None, :]   # [60, 256]
    need = idx.max() + 1
    for a in range(0, B, chunk):
        blk = pcm[a:a + chunk]
        if blk.shape[1] < need:
            blk = np.pad(blk, ((0, 0), (0, need - blk.shape[1])))
        fr = blk[:, idx].reshape(-1, FFT_SIZE)
        out[a:a + chunk] = frames_to_spec(fr).reshape(len(blk), NUM_FRAMES, NUM_MEL_BINS)
    return out[..., None]


def features_float(audio_batch):
    """Drop-in for voice_features.extract_features(): float audio in [-1, 1]
    (1.0 = full scale, as the board sees int16/32768) -> device features."""
    pcm = np.clip(np.round(np.asarray(audio_batch, np.float64) * 32768.0), -32768, 32767).astype(np.int64)
    return features(pcm)
