# Run in Google Colab or locally on macOS:
# pip install tensorflow tensorflow-datasets librosa edge-tts soundfile numpy scipy

import os
import asyncio
import random
import glob
import numpy as np
import soundfile as sf
import scipy.signal
import librosa
import tensorflow as tf
import tensorflow_datasets as tfds
import edge_tts

# ==============================================================================
# 1. CONFIGURATION (Edit TARGET_WORDS anytime to augment your vocabulary)
# ==============================================================================
# The robot's wake name ("marvin", two syllables, in Google Speech Commands so the base model has crowd data for it)
# is the last word: firmware (Board/voice_cmd.c) arms command listening when it hears VOICE_CMD_MARVIN.
WAKE_WORD = "marvin"
TARGET_WORDS = ["stop", "go", "left", "right", "back", "sleep", "fast", "play", "off", WAKE_WORD]
ALL_CLASSES = TARGET_WORDS + ["unknown", "silence"]

SAMPLE_RATE = 8000      # 8 kHz captures speech formants up to 4 kHz & halves RP2040 FFT work
CLIP_SAMPLES = 8000     # 1.0 second window
FFT_SIZE = 256          # 32 ms window
HOP_SIZE = 128          # 16 ms hop -> 61 frames (we take 60 frames)
NUM_FRAMES = 60
NUM_MEL_BINS = 20
SAMPLES_PER_CLASS = 800 # Balanced dataset size per class

# ==============================================================================
# 2. CROWD-SOURCED + NEURAL TTS DATASET BUILDER
# ==============================================================================
TTS_VOICES = [
    # "en-US-DavisNeural" removed: retired by Microsoft (edge_tts.list_voices()
    # no longer lists it), fails NoAudioReceived on every call/rate -- not a
    # rate-limit or network issue, confirmed by testing it in isolation.
    "en-US-GuyNeural", "en-US-JennyNeural", "en-US-AriaNeural",
    "en-GB-SoniaNeural", "en-GB-RyanNeural", "en-AU-NatashaNeural", "en-CA-LiamNeural"
]


async def generate_tts_clips(word, out_dir, count):
    os.makedirs(out_dir, exist_ok=True)
    existing = glob.glob(f"{out_dir}/aug_*.wav")
    if len(existing) >= count:
        return

    print(f"Synthesizing {count} diverse TTS variations for '{word}'...")
    base_files = []
    for v_idx, voice in enumerate(TTS_VOICES):
        for rate in ["-15%", "+0%", "+15%"]:
            mp3_path = f"{out_dir}/base_{v_idx}_{rate}.mp3"
            wav_path = f"{out_dir}/base_{v_idx}_{rate}.wav"
            if not os.path.exists(wav_path):
                # edge_tts's websocket call to Microsoft's endpoint drops
                # with NoAudioReceived under this script's rapid
                # back-to-back request rate (hundreds of calls across
                # TTS_VOICES x rates x TARGET_WORDS with no delay between
                # them) -- confirmed by hand: the exact same (word, voice,
                # rate) succeeds immediately in isolation, so this is the
                # endpoint throttling a hot connection, not a bad request.
                # Retry with longer backoff, and pace every call (even
                # successful ones) so later requests in the same run don't
                # retrigger it.
                for attempt in range(6):
                    try:
                        comm = edge_tts.Communicate(word, voice, rate=rate)
                        await comm.save(mp3_path)
                        break
                    except edge_tts.exceptions.NoAudioReceived:
                        if attempt == 5:
                            raise
                        await asyncio.sleep(5.0 * (attempt + 1))
                await asyncio.sleep(0.5)
                y, _ = librosa.load(mp3_path, sr=SAMPLE_RATE, mono=True)
                y, _ = librosa.effects.trim(y, top_db=25)
                sf.write(wav_path, y, SAMPLE_RATE)
            base_files.append(wav_path)

    bases = [sf.read(f)[0] for f in base_files]
    for i in range(count):
        y = random.choice(bases).copy()
        if random.random() < 0.7:
            steps = random.uniform(-2.5, 2.5)
            y = librosa.effects.pitch_shift(y, sr=SAMPLE_RATE, n_steps=steps)

        out = np.zeros(CLIP_SAMPLES, dtype=np.float32)
        if len(y) >= CLIP_SAMPLES:
            start = random.randint(0, len(y) - CLIP_SAMPLES)
            out = y[start:start + CLIP_SAMPLES]
        else:
            offset = random.randint(0, CLIP_SAMPLES - len(y))
            out[offset:offset + len(y)] = y

        out *= random.uniform(0.5, 1.0)
        sf.write(f"{out_dir}/aug_{i:04d}.wav", out, SAMPLE_RATE)


# real_recordings/rec_<word>_<NN>.raw -- 16-bit signed PCM, mono, 8kHz,
# little-endian: pulled via this board's own `send <name>` YMODEM command
# straight off Robot/storage/fs (see voice_record.c), so these are real
# captures through the actual onboard mic, not synthetic TTS/Speech-
# Commands audio. Variable length (voice_record.c's VAD-gated capture, not
# a fixed window) and carrying ~320ms of pre-roll silence from
# voice_record.c's own ring buffer before the word actually starts.
#
# A first fine-tune attempt placed these un-trimmed at the start of the
# CLIP_SAMPLES buffer (same convention as the "back"/"backward" special
# case below) on the theory that the pre-roll just meant "not cut off,
# unlike an un-padded clip" -- harmless. It wasn't: every other class
# (TTS clips librosa-trimmed to the word itself, Speech Commands' own
# near-onset recordings) has its word starting close to sample 0, so the
# frozen model's conv features implicitly learned "word begins in the
# first few frames". Confirmed on real hardware (well, real training
# data): fine-tuning JUST the final Dense layer on these clips -- the
# easiest possible fit, ~187 parameters on 27 examples -- never got past
# chance accuracy (1/9) even after 50 full-batch epochs, while a
# correctly-aligned clip should be trivial for a linear head to memorize.
# Trimming the leading silence here (same librosa top_db=25 convention
# generate_tts_clips already uses) re-aligns word onset to match every
# other class before the buffer padding happens.
REAL_RECORDINGS_DIR = os.environ.get("REAL_DIR", "real_recordings_curated")


REAL_HOLDOUT = []   # (word, clip) for takes named by HOLDOUT_TAKE (e.g. "02"); eval only


# The board does not hand its model a trimmed word: src/voice_frontend.c arms a
# window ONSET_FRAMES loud hops (frame energy > ONSET_ENERGY) after the word
# starts and the window begins ONSET_PREROLL hops before the first loud one. A
# soft opening ("p" of play, "r" of right) is simply not loud, so the board's
# window starts well into the word. Training on trimmed windows (word at frame 0)
# scored 68/70 in the host replay of a live session and only 56/70 on the board;
# windows built the board's way score alike on both. Keep these three equal to
# the firmware's ONSET_* defines. WINDOW=trim restores the old trimmed windows.
ONSET_ENERGY, ONSET_FRAMES = 600000, 3
ONSET_PREROLL = int(os.environ.get("ONSET_PREROLL", 6))


def board_window_start(pcm_i16):
    """Sample where the board's window would start for this clip (may be < 0), or None if it never triggers."""
    hops = len(pcm_i16) // HOP_SIZE
    e = ((pcm_i16[:hops * HOP_SIZE].astype(np.int64).reshape(hops, HOP_SIZE) ** 2) >> 8).sum(axis=1)
    loud = e > ONSET_ENERGY
    for h in range(hops - ONSET_FRAMES + 1):
        if loud[h:h + ONSET_FRAMES].all():
            return (h - ONSET_PREROLL - 1) * HOP_SIZE      # frame 0 also needs the hop before it
    return None


def clip_to_window(pcm_i16, seed=0):
    """One recorded clip (int16 PCM with a quiet lead-in) -> the 1 s float window
    the model trains on, cut the way the board cuts it (see above). Native level
    is kept (the board's features depend on absolute amplitude); anything the
    clip does not cover is filled with the clip's own noise floor."""
    pcm = pcm_i16.astype(np.float32) / 32768.0
    noise_std = float(np.std(pcm[:int(0.2 * SAMPLE_RATE)])) if len(pcm) > 1600 else 0.0
    rng = np.random.default_rng(seed)
    start = board_window_start(pcm_i16) if os.environ.get("WINDOW", "board") == "board" else None
    clip = (rng.standard_normal(CLIP_SAMPLES) * noise_std).astype(np.float32)
    if start is None:      # never loud enough to trigger the board: trim like before
        pcm, _ = librosa.effects.trim(pcm, top_db=25)
        n = min(len(pcm), CLIP_SAMPLES)
        clip[:n] = pcm[:n]
        return clip
    src = pcm[max(start, 0):max(start, 0) + CLIP_SAMPLES]
    off = max(-start, 0)                       # clip began after the window would have: noise before it
    n = min(len(src), CLIP_SAMPLES - off)
    clip[off:off + n] = src[:n]
    return clip


def load_real_recordings():
    counts = {w: 0 for w in TARGET_WORDS + ["unknown"]}    # "unknown": quiet-watch windows (live_trainer.py --quiet), the board's own false triggers
    clips = {w: [] for w in TARGET_WORDS + ["unknown"]}
    holdout_takes = set(t for t in os.environ.get("HOLDOUT_TAKE", "").split(",") if t)
    dirs = [d for d in REAL_RECORDINGS_DIR.split(":") if os.path.isdir(d)]    # REAL_DIR may list several folders
    for path in sorted(p for d in dirs for p in glob.glob(f"{d}/rec_*.raw")):
        base = os.path.basename(path)[len("rec_"):-len(".raw")]
        word = base.rsplit("_", 1)[0]  # rec_<word>_<NN>.raw -> <word>
        if word not in clips:
            continue
        clip = clip_to_window(np.fromfile(path, dtype="<i2"), len(clips[word]) + 7)
        if base.rsplit("_", 1)[1] in holdout_takes:
            REAL_HOLDOUT.append((word, clip))
            continue
        clips[word].append(clip)
        counts[word] += 1
    if any(counts.values()):
        print(f"Loaded real on-device recordings: {counts}")
    return clips


def augment_real(clips, labels, copies, rng):
    """Turn the few real clips into many plausible variants: the word onset
    shifts a little (<=0.12 s, never earlier -- onset-near-zero is the
    convention every class shares), spectral tilt jitters (one-zero filter,
    covers voice/room/mic differences) and the level varies 0.5-1.5x. White
    noise is off by default (AUG_NOISE=1): it taught the model the artifact."""
    out, out_y = [], []
    for clip, lab in zip(clips, labels):
        for k in range(copies):
            if k == 0:   # always train on the clip exactly as the device will see it
                out.append(clip); out_y.append(lab); continue
            # The board's 16 ms hop grid lands anywhere against the word, so the
            # onset moves a little earlier or a lot later; the room is never silent.
            sh = int(rng.integers(-192, int(0.12 * SAMPLE_RATE)))
            floor = float(clip[:512].std())          # window starts ~7 quiet hops before the word
            fill = rng.normal(0, floor, abs(sh)).astype(np.float32)
            x = (np.concatenate([fill, clip]) if sh >= 0 else np.concatenate([clip[-sh:], fill]))[:CLIP_SAMPLES]
            if os.environ.get("AUG_TILT", "1") == "1":
                a = rng.uniform(-0.25, 0.25)
                x = scipy.signal.lfilter([1.0, -a], [1.0], x).astype(np.float32)
            if os.environ.get("AUG_NOISE", "0") == "1":
                snr = rng.uniform(30, 45)
                x = x + rng.normal(0, 10 ** (-snr / 20) * 0.5, CLIP_SAMPLES).astype(np.float32)
            x = np.clip(x * rng.uniform(0.5, 1.5), -1.0, 1.0).astype(np.float32)   # level varies between takes
            out.append(x)
            out_y.append(lab)
    return np.array(out, np.float32), np.array(out_y, np.int32)


def prepare_datasets():
    # Real on-device recordings are deliberately NOT mixed in here -- see
    # the fine-tune pass in __main__ for why (blended into ~800/class
    # synthetic samples, ~27 real clips are outnumbered too badly to shift
    # anything; this keeps the base synthetic set undiluted).
    print("Loading Google Speech Commands v2...")
    ds, info = tfds.load("speech_commands", split="train", with_info=True)
    label_names = info.features["label"].names

    buckets = {c: [] for c in ALL_CLASSES}
    bg_noises = []

    for ex in tfds.as_numpy(ds):
        lbl = label_names[ex["label"]]
        audio = scipy.signal.decimate(ex["audio"].astype(np.float32) / 32768.0, 2)
        audio = np.pad(audio, (0, max(0, CLIP_SAMPLES - len(audio))))[:CLIP_SAMPLES]

        if lbl == "_background_noise_":
            bg_noises.append(audio)
        elif lbl in TARGET_WORDS and len(buckets[lbl]) < SAMPLES_PER_CLASS:
            buckets[lbl].append(audio)
        elif lbl == "backward" and "back" in TARGET_WORDS and len(buckets["back"]) < SAMPLES_PER_CLASS:
            trimmed = np.zeros(CLIP_SAMPLES, dtype=np.float32)
            trimmed[:4400] = audio[:4400]
            buckets["back"].append(trimmed)
        elif lbl not in TARGET_WORDS and lbl != "_silence_" and len(buckets["unknown"]) < SAMPLES_PER_CLASS:
            if random.random() < 0.08:
                buckets["unknown"].append(audio)

    for w in TARGET_WORDS:
        if len(buckets[w]) < SAMPLES_PER_CLASS:
            needed = SAMPLES_PER_CLASS - len(buckets[w])
            out_dir = f"tts_cache/{w}"
            asyncio.run(generate_tts_clips(w, out_dir, needed))
            for f in sorted(glob.glob(f"{out_dir}/aug_*.wav"))[:needed]:
                buckets[w].append(sf.read(f)[0].astype(np.float32))

    for _ in range(SAMPLES_PER_CLASS):
        noise = random.choice(bg_noises) if bg_noises else np.random.randn(CLIP_SAMPLES) * 0.005
        buckets["silence"].append((noise * random.uniform(0.05, 0.4)).astype(np.float32))

    x_audio, y_labels = [], []
    for idx, cls_name in enumerate(ALL_CLASSES):
        for clip in buckets[cls_name]:
            if cls_name != "silence" and bg_noises and random.random() < 0.6:
                clip = clip + random.choice(bg_noises) * random.uniform(0.05, 0.25)
            peak = np.max(np.abs(clip)) + 1e-6
            clip = (clip / peak) * random.uniform(0.15, 0.7)   # device speech peaks 5k-23k of 32768
            x_audio.append(clip)
            y_labels.append(idx)

    return np.array(x_audio, dtype=np.float32), np.array(y_labels, dtype=np.int32)


# ==============================================================================
# 2b. DEVICE FRONT-END RESPONSE (applied to the synthetic/crowd-sourced clips)
# ==============================================================================
# Real on-device clips already carry the board's front end; the synthetic and
# Speech-Commands clips are flat, so a model trained only on them sees a very
# different spectral tilt than the device produces (measured: zero-shot
# accuracy on real clips ~ chance). Reproduce the device chain here:
#   CIC4 decimate-by-320 droop  sinc(f/8000)^4   (-3.7 dB@2k, -8 dB@3k, -16 dB@4k)
#   DC blocker                  y = x - x1 + 0.995 y1       (voice_cmd.c)
#   120 Hz notch, r = 0.98      (voice_cmd.c hum_notch)
def apply_device_response(x):
    f = np.fft.rfftfreq(CLIP_SAMPLES, 1.0 / SAMPLE_RATE)
    droop = np.sinc(f / SAMPLE_RATE) ** 4
    w = 2 * np.pi * 120.0 / SAMPLE_RATE
    r = 0.98
    nb = [1.0, -2 * np.cos(w), 1.0]
    na = [1.0, -2 * r * np.cos(w), r * r]
    out = np.empty_like(x)
    for i in range(len(x)):
        y = np.fft.irfft(np.fft.rfft(x[i]) * droop, CLIP_SAMPLES)
        y = scipy.signal.lfilter([1.0, -1.0], [1.0, -0.995], y)
        y = scipy.signal.lfilter(nb, na, y)
        out[i] = y
    return out.astype(np.float32)


# ==============================================================================
# 3. EXACT RP2040-COMPATIBLE LOG-MEL FEATURE EXTRACTOR
# ==============================================================================
from voice_features import build_mel_filterbank, MEL_FBANK, HANN_WIN, extract_features  # noqa: E402
if os.environ.get("DEVICE_FEATURES", "1") == "1":
    # The board's features are fixed-point (1/2-scaled Q15 FFT, truncating shifts,
    # polynomial twiddles): quiet signals and the high mel bins come out very
    # different from the float log-mel above (mean |diff| ~18 of +-128, 11/17 vs
    # 6/17 right on the same live audio). device_features.py reproduces
    # src/voice_frontend.c bit for bit (verified against captured board windows),
    # so train on that. It depends on absolute level, hence the level handling
    # below: clips keep realistic int16 amplitudes instead of peak-normalising.
    from device_features import features_float as extract_features  # noqa: E402


# ==============================================================================
# 4. COMPACT DS-CNN MODEL (~16 KB) & INT8 QUANTIZATION
# ==============================================================================
def build_dscnn(num_classes):
    inp = tf.keras.Input(shape=(NUM_FRAMES, NUM_MEL_BINS, 1))
    x = tf.keras.layers.Conv2D(16, (3, 3), strides=(2, 2), padding="same", use_bias=True)(inp)
    x = tf.keras.layers.BatchNormalization()(x)
    x = tf.keras.layers.ReLU(max_value=6.0)(x)

    for _ in range(2):
        x = tf.keras.layers.DepthwiseConv2D((3, 3), padding="same", use_bias=True)(x)
        x = tf.keras.layers.BatchNormalization()(x)
        x = tf.keras.layers.ReLU(max_value=6.0)(x)
        x = tf.keras.layers.Conv2D(16, (1, 1), padding="same", use_bias=True)(x)
        x = tf.keras.layers.BatchNormalization()(x)
        x = tf.keras.layers.ReLU(max_value=6.0)(x)

    x = tf.keras.layers.GlobalAveragePooling2D()(x)
    out = tf.keras.layers.Dense(num_classes)(x)
    return tf.keras.Model(inp, out)


# ==============================================================================
# 5. EXPORT TO PURE C99 HEADER (`voice_model_weights.h`)
# ==============================================================================
# NOTE: this used to walk interpreter.get_tensor_details() and export every
# int8/int32 tensor it saw, assuming they'd come out in a convenient
# [layer1_weight, layer1_bias, layer2_weight, ...] order. They don't:
# tensor_details lists EVERY tensor in the graph -- activations (including
# the input tensor and every intermediate conv output) as well as the real
# weight/bias constants -- in TFLite's internal tensor-index order, not
# graph execution order. Worse, interpreter.invoke() was never called, so
# reading an activation tensor via get_tensor() returned whatever garbage
# was sitting in its (unexecuted) arena slot, not real data. The old
# "t['shape'].size > 0" filter did not help: t['shape'] is the tensor's
# *shape array*, so .size is its number of dimensions, which is >0 for
# every real tensor -- it excluded nothing.
#
# This version walks the interpreter's own op list (_get_ops_details() --
# there is no public API for graph topology, only for tensors) in real
# execution order, and for each CONV_2D / DEPTHWISE_CONV_2D /
# FULLY_CONNECTED / MEAN op pulls out exactly that op's own weight, bias,
# and input/output quantization (scale, zero_point) -- the actual
# information board-NanoRP2040/src/voice_infer.c needs to dequantize,
# accumulate, and requantize each layer correctly, instead of the fixed
# "shift=8, clamp to [0,127]" guess the old hand-written kernel used.
def export_to_c_header(tflite_model_bytes, filename="voice_model_weights.h"):
    interpreter = tf.lite.Interpreter(model_content=tflite_model_bytes)
    interpreter.allocate_tensors()

    tensors = {t["index"]: t for t in interpreter.get_tensor_details()}
    ops = interpreter._get_ops_details()
    weighted_ops = [op for op in ops if op["op_name"] in
                    ("CONV_2D", "DEPTHWISE_CONV_2D", "FULLY_CONNECTED", "MEAN")]

    def quant(tensor_idx):
        q = tensors[tensor_idx]["quantization_parameters"]
        return q["scales"], q["zero_points"]

    def write_array(f, name, ctype, values):
        flat = np.asarray(values).flatten()
        f.write(f"static const {ctype} {name}[{len(flat)}] = {{\n    ")
        f.write(", ".join(map(str, flat)) + "\n};\n")

    with open(filename, "w") as f:
        f.write("// Auto-generated Pure C99 INT8 Voice Model for RP2040 TimbreOS\n")
        f.write("//\n")
        f.write("// opN below is the Nth weighted op of the quantized graph, in real\n")
        f.write("// execution order (see export_to_c_header() in\n")
        f.write("// train_and_export_voice.py for how that order and each op's\n")
        f.write("// quantization parameters were obtained).\n")
        f.write("#ifndef VOICE_MODEL_WEIGHTS_H\n#define VOICE_MODEL_WEIGHTS_H\n\n")
        f.write("#include <stdint.h>\n\n")
        f.write(f"#define VOICE_NUM_CLASSES {len(ALL_CLASSES)}\n")
        f.write(f"#define VOICE_NUM_FRAMES  {NUM_FRAMES}\n")
        f.write(f"#define VOICE_NUM_MELS    {NUM_MEL_BINS}\n\n")

        f.write("typedef enum {\n")
        for idx, c in enumerate(ALL_CLASSES):
            f.write(f"    VOICE_CMD_{c.upper()} = {idx},\n")
        f.write("} voice_cmd_t;\n\n")

        f.write("static const char* const VOICE_CMD_NAMES[VOICE_NUM_CLASSES] = {\n")
        for c in ALL_CLASSES:
            f.write(f'    "{c.upper()}",\n')
        f.write("};\n\n")

        hann_q15 = np.round(HANN_WIN * 32767).astype(np.int16)
        f.write(f"static const int16_t HANN_WINDOW_Q15[{FFT_SIZE}] = {{\n    ")
        f.write(", ".join(map(str, hann_q15)) + "\n};\n\n")

        f.write(f"static const uint16_t MEL_FBANK_Q15[{NUM_MEL_BINS}][{FFT_SIZE // 2 + 1}] = {{\n")
        for m in range(NUM_MEL_BINS):
            row_q15 = np.round(MEL_FBANK[m] * 32767).astype(np.uint16)
            f.write("    {" + ", ".join(map(str, row_q15)) + "},\n")
        f.write("};\n\n")

        for op_idx, op in enumerate(weighted_ops):
            name = op["op_name"]
            in_idx, out_idx = op["inputs"][0], op["outputs"][0]
            in_scale, in_zp = quant(in_idx)
            out_scale, out_zp = quant(out_idx)

            f.write(f"\n// op{op_idx}: {name}\n")
            f.write(f"#define OP{op_idx}_INPUT_SCALE  {float(in_scale[0])}f\n")
            f.write(f"#define OP{op_idx}_INPUT_ZP     {int(in_zp[0])}\n")
            f.write(f"#define OP{op_idx}_OUTPUT_SCALE {float(out_scale[0])}f\n")
            f.write(f"#define OP{op_idx}_OUTPUT_ZP    {int(out_zp[0])}\n")

            if name == "MEAN":
                continue  # no weights -- just the quantization above

            w_idx, b_idx = op["inputs"][1], op["inputs"][2]
            weight = interpreter.get_tensor(w_idx)
            bias = interpreter.get_tensor(b_idx)
            w_scale, _w_zp = quant(w_idx)  # int8 kernel zero_points are always 0

            if name == "CONV_2D" and weight.shape[-1] == 1:
                # First layer only (in_channels == 1): native TFLite layout
                # is [O,H,W,I=1]; voice_infer.c's conv2d_3x3_s2() indexes
                # weights as ((ky*3+kx)*out_c)+c, i.e. [H,W,O].
                out_c = weight.shape[0]
                w_flat = np.transpose(weight.squeeze(-1), (1, 2, 0))
                scale_len = out_c
            elif name == "DEPTHWISE_CONV_2D":
                # Native [1,H,W,C] already matches dw_conv2d_3x3_s1()'s
                # ((ky*3+kx)*channels)+c indexing once the leading 1 is
                # dropped.
                channels = weight.shape[-1]
                w_flat = weight.squeeze(0)
                scale_len = channels
            elif name == "CONV_2D":
                # The 1x1 pointwise convs: native [O,1,1,I] already
                # matches pw_conv2d_1x1()'s oc*in_c+ic indexing once
                # flattened.
                out_c, in_c = weight.shape[0], weight.shape[-1]
                w_flat = weight.reshape(out_c, in_c)
                scale_len = out_c
            else:  # FULLY_CONNECTED
                # Native [out_features, in_features] already matches
                # voice_infer_run()'s cls*16+c indexing.
                w_flat = weight
                scale_len = weight.shape[0]

            write_array(f, f"op{op_idx}_weight", "int8_t", w_flat)
            write_array(f, f"op{op_idx}_bias", "int32_t", bias)
            w_scale_arr = np.resize(np.asarray(w_scale, dtype=np.float32), scale_len)
            f.write(f"static const float op{op_idx}_weight_scale[{scale_len}] = {{\n    ")
            f.write(", ".join(f"{v}f" for v in w_scale_arr) + "\n};\n")

        f.write("\n#endif // VOICE_MODEL_WEIGHTS_H\n")
    print(f"Exported pure C header: {filename}")


def int8_predict(tfl, feats):
    it = tf.lite.Interpreter(model_content=tfl); it.allocate_tensors()
    i, o = it.get_input_details()[0], it.get_output_details()[0]
    sc, zp = i["quantization"]
    out = []
    for f in feats:
        it.set_tensor(i["index"], np.clip(np.round(f[None] / sc + zp), -128, 127).astype(np.int8))
        it.invoke()
        out.append(int(np.argmax(it.get_tensor(o["index"])[0])))
    return np.array(out)


def quantize_model(model, synth_feats, real_feats=None):
    """INT8 TFLite bytes. Ranges are calibrated on synthetic AND real features."""
    calib = [synth_feats[i:i + 1] for i in range(min(100, len(synth_feats)))]
    if real_feats is not None:
        calib += [real_feats[i:i + 1] for i in range(0, len(real_feats), max(1, len(real_feats) // 100))]

    def rep_dataset():
        for c in calib:
            yield [c]

    converter = tf.lite.TFLiteConverter.from_keras_model(model)
    converter.optimizations = [tf.lite.Optimize.DEFAULT]
    converter.representative_dataset = rep_dataset
    converter.target_spec.supported_ops = [tf.lite.OpsSet.TFLITE_BUILTINS_INT8]
    converter.inference_input_type = tf.int8
    converter.inference_output_type = tf.int8
    return converter.convert()


# ==============================================================================
# MAIN PIPELINE
# ==============================================================================
if __name__ == "__main__":
    x_raw, y = prepare_datasets()
    x_raw = apply_device_response(x_raw)
    # Synthetic clips are padded with exact digital zeros; on the device the
    # word always sits in a live noise floor (quiet-room floor is ~35-45 dB
    # below the speech peak). Give every training clip one, 0.003-0.03 of a
    # 0.9-peak signal, so the model has seen speech-in-noise, not speech-in-zeros.
    _rng = np.random.default_rng(1)
    x_raw = x_raw + (_rng.uniform(0.001, 0.02, (len(x_raw), 1)) *
                     _rng.standard_normal(x_raw.shape)).astype(np.float32)   # rms 33-650 in int16 units
    print("Extracting RP2040 log-Mel spectrograms...")
    x = extract_features(x_raw)

    if os.environ.get("ADAPT"):
        # Channel adaptation. The synthetic/Speech-Commands speech spectrum
        # differs from what this mic+speaker produces (measured: real is
        # +2-3 dB at the lowest mel bins and 2-6 dB lower around bins 6-10).
        # A per-mel-bin gain is one constant per bin in the log-mel domain, so
        # add the measured (real - training) speech-frame profile to every
        # training feature; real clips are left untouched.
        def _speech_profile(audio, feats):
            out = []
            for i in range(len(audio)):
                e = np.array([np.sum(audio[i][k * HOP_SIZE:k * HOP_SIZE + FFT_SIZE] ** 2)
                              for k in range(NUM_FRAMES)])
                out.append(feats[i, e > 0.25 * e.max(), :, 0].mean(0))
            return np.mean(out, axis=0)
        _rc = load_real_recordings()
        REAL_HOLDOUT.clear()   # the real loader is called again below
        _ra = np.array([c for w in TARGET_WORDS for c in _rc[w]], np.float32)
        _sel = np.random.default_rng(3).choice(len(x_raw), size=min(1500, len(x_raw)), replace=False)
        _d = _speech_profile(_ra, extract_features(_ra)) - _speech_profile(x_raw[_sel], x[_sel])
        print("ADAPT per-bin offset (feature units):", np.round(_d, 0))
        x = np.clip(x + _d.reshape(1, 1, -1, 1), -128.0, 127.0).astype(np.float32)

    perm = np.random.permutation(len(x))
    x, y = x[perm], y[perm]
    split = int(0.85 * len(x))
    x_train, y_train = x[:split], y[:split]
    x_val, y_val = x[split:], y[split:]

    model = build_dscnn(len(ALL_CLASSES))
    model.compile(
        optimizer=tf.keras.optimizers.Adam(1e-3),
        loss=tf.keras.losses.SparseCategoricalCrossentropy(from_logits=True),
        metrics=["accuracy"],
    )
    model.fit(x_train, y_train, validation_data=(x_val, y_val), epochs=25, batch_size=64)

    # Fine-tune pass on real on-device recordings only. Blending the ~27 real
    # clips into the ~7200-sample synthetic set (prepare_datasets() no longer
    # does this) outnumbers them 267:1, so they barely move the decision
    # boundary. Training a short, low-LR pass on ONLY the real clips -- after
    # the base model already has the general word/silence/unknown distinction
    # from synthetic data -- lets them actually specialize the model to this
    # mic+speaker instead of getting averaged away. Low LR + few epochs is
    # deliberate: 27 samples is easy to overfit, and the val set below (drawn
    # entirely from synthetic data) is watched each epoch so a real collapse
    # in general accuracy is visible, not silent.
    real_clips = load_real_recordings()
    if any(real_clips.values()):
        x_real_raw, y_real = [], []
        for w in TARGET_WORDS + ["unknown"]:
            for clip in real_clips[w]:
                x_real_raw.append(clip)
                y_real.append(ALL_CLASSES.index(w))
        x_real_raw = np.array(x_real_raw, dtype=np.float32)
        y_real = np.array(y_real, dtype=np.int32)
        x_real = extract_features(x_real_raw)

        zero_shot_logits = model.predict(x_real, verbose=0)
        zero_shot_pred = np.argmax(zero_shot_logits, axis=1)
        print("Zero-shot (pre-fine-tune) predictions on real clips:")
        for i in range(len(y_real)):
            print(f"  true={ALL_CLASSES[y_real[i]]:8s} pred={ALL_CLASSES[zero_shot_pred[i]]:8s}"
                  f" logits={np.round(zero_shot_logits[i], 1)}")

        print(f"Fine-tuning on {len(x_real)} real recordings (augmented)...")
        # The earlier version fit all clips as ONE batch for 30 epochs = 30
        # weight updates at lr 2e-4, which cannot move the model; training
        # accuracy never left chance. Fit many augmented variants of the real
        # clips, mixed with synthetic samples so general ability is retained.
        rng = np.random.default_rng(0)
        x_aug_raw, y_aug = augment_real(x_real_raw, y_real, int(os.environ.get("FT_COPIES", 60)), rng)
        x_aug = extract_features(x_aug_raw)
        keep = rng.choice(len(x_train), size=min(int(os.environ.get("FT_SYNTH", 1500)), len(x_train)), replace=False)
        x_ft = np.concatenate([x_aug, x_train[keep]])
        y_ft = np.concatenate([y_aug, y_train[keep]])
        # BatchNorm is left trainable: its running statistics came from
        # synthetic audio, and the device audio sits well off them.
        model.compile(
            optimizer=tf.keras.optimizers.Adam(1e-3),
            loss=tf.keras.losses.SparseCategoricalCrossentropy(from_logits=True),
            metrics=["accuracy"],
        )
        # BatchNorm's running statistics make the inference-mode model jump
        # around from epoch to epoch while training accuracy stays flat (real
        # clips 110..128 of 144 and synthetic val 26%..51% between final
        # epochs), so the last epoch is a coin flip. Keep the epoch that does
        # best on the real originals plus the synthetic val set instead.
        class BestEpoch(tf.keras.callbacks.Callback):
            best, weights, epoch = -1.0, None, 0
            def on_epoch_end(self, epoch, logs=None):
                real = float(np.mean(np.argmax(self.model.predict(x_real, verbose=0), axis=1) == y_real))
                score = real + logs["val_accuracy"]
                if score > self.best:
                    self.best, self.weights, self.epoch = score, self.model.get_weights(), epoch + 1
        best = BestEpoch()
        model.fit(x_ft, y_ft, validation_data=(x_val, y_val), epochs=int(os.environ.get("FT_EPOCHS", 40)), batch_size=64, shuffle=True, callbacks=[best], verbose=2)
        model.set_weights(best.weights)
        print(f"Kept fine-tune epoch {best.epoch} (real+val score {best.best:.3f})")
        if REAL_HOLDOUT:
            xh = extract_features(np.array([c for _, c in REAL_HOLDOUT], np.float32))
            yh = np.array([ALL_CLASSES.index(w) for w, _ in REAL_HOLDOUT])
            ph = np.argmax(model.predict(xh, verbose=0), axis=1)
            print("HOLDOUT real-clip accuracy: %d/%d" % (int(np.sum(ph == yh)), len(yh)))
            for i in range(len(yh)):
                print(f"  HOLDOUT true={ALL_CLASSES[yh[i]]:8s} pred={ALL_CLASSES[ph[i]]}")
        pr = np.argmax(model.predict(x_real, verbose=0), axis=1)
        print("Real-clip TRAIN accuracy after fine-tune: %d/%d" % (int(np.sum(pr == y_real)), len(y_real)))
    else:
        print("No real recordings found -- skipping fine-tune pass.")

    # Calibrate the INT8 ranges on real clips as well as synthetic: the
    # fine-tuned BatchNorm layers shifted their activations toward device audio,
    # and ranges taken from synthetic data alone saturated them (the board then
    # answered "sleep" to everything).
    real_feats = globals().get("x_real")
    tflite_quant = quantize_model(model, x_train[:100], real_feats)

    # What the board will actually run: the INT8 model, not the float one.
    if real_feats is not None:
        print("INT8 real-clip TRAIN accuracy: %d/%d" % (int(np.sum(int8_predict(tflite_quant, real_feats) == y_real)), len(y_real)))
        if REAL_HOLDOUT:
            print("INT8 HOLDOUT real-clip accuracy: %d/%d" % (int(np.sum(int8_predict(tflite_quant, xh) == yh)), len(yh)))
    open("voice_model.tflite", "wb").write(tflite_quant)
    # For live_trainer.py: the float model to keep adapting, plus a slice of the
    # synthetic set (incl. unknown/silence) to replay so adapting does not
    # forget what the real clips never cover.
    model.save("voice_model.keras")
    ridx = np.random.default_rng(5).choice(len(x_train), size=min(1200, len(x_train)), replace=False)
    np.savez_compressed("voice_replay.npz", x=x_train[ridx], y=y_train[ridx])

    export_to_c_header(tflite_quant, "voice_model_weights.h")
