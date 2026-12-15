"""The trainer's log-mel feature extractor, shared with the host tools that
compare it against the board (compare_features.py). Must match
src/voice_frontend.c -- see extract_features()."""
import numpy as np

SAMPLE_RATE = 8000
FFT_SIZE = 256
HOP_SIZE = 128
NUM_FRAMES = 60
NUM_MEL_BINS = 20


def build_mel_filterbank():
    low_mel = 2595.0 * np.log10(1.0 + 100.0 / 700.0)
    high_mel = 2595.0 * np.log10(1.0 + 3800.0 / 700.0)
    mel_points = np.linspace(low_mel, high_mel, NUM_MEL_BINS + 2)
    hz_points = 700.0 * (10.0 ** (mel_points / 2595.0) - 1.0)
    bins = np.floor((FFT_SIZE + 1) * hz_points / SAMPLE_RATE).astype(int)

    fbank = np.zeros((NUM_MEL_BINS, FFT_SIZE // 2 + 1), dtype=np.float32)
    for m in range(1, NUM_MEL_BINS + 1):
        f_m_minus, f_m, f_m_plus = bins[m - 1], bins[m], bins[m + 1]
        for k in range(f_m_minus, f_m):
            fbank[m - 1, k] = (k - f_m_minus) / max(1, (f_m - f_m_minus))
        for k in range(f_m, f_m_plus):
            fbank[m - 1, k] = (f_m_plus - k) / max(1, (f_m_plus - f_m))
    return fbank


MEL_FBANK = build_mel_filterbank()
HANN_WIN = np.hanning(FFT_SIZE).astype(np.float32)


def extract_features(audio_batch):
    # Must match board-NanoRP2040/src/voice_frontend.c's fixed-point pipeline
    # exactly, or the INT8 quantizer calibrates against a distribution the
    # device never actually produces:
    #   - magnitude is the device's cheap |re|+|im| L1 approximation, not
    #     the true sqrt(re^2+im^2) (no sqrt on a Cortex-M0+ with no FPU);
    #   - normalization is a PER-FRAME mean subtraction only (over the mel
    #     axis, within a single frame -- fe->spectrogram columns are
    #     written one frame at a time and never see other frames), with no
    #     std-normalization (voice_frontend.c has no float divider on
    #     device, just a fixed >>10 on a Q16 log value). The 64x below is
    #     that exact scale factor: Q16 ln() difference >> 10 is the same as
    #     multiplying the real-valued ln() difference by 2^16/2^10 = 64.
    features = np.zeros((len(audio_batch), NUM_FRAMES, NUM_MEL_BINS, 1), dtype=np.float32)
    for i, wav in enumerate(audio_batch):
        for t in range(NUM_FRAMES):
            start = t * HOP_SIZE
            frame = wav[start:start + FFT_SIZE] * HANN_WIN
            spec = np.fft.rfft(frame)
            mag = np.abs(spec.real) + np.abs(spec.imag)
            mel_spec = np.dot(MEL_FBANK, mag)
            features[i, t, :, 0] = np.log(mel_spec + 1e-4)

    mean = np.mean(features, axis=2, keepdims=True)
    return np.clip(64.0 * (features - mean), -128.0, 127.0)
