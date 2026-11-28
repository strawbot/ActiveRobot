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
TARGET_WORDS = ["stop", "go", "left", "right", "back", "sleep", "fast", "play", "off"]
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


def prepare_datasets():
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
            clip = (clip / peak) * random.uniform(0.6, 0.98)
            x_audio.append(clip)
            y_labels.append(idx)

    return np.array(x_audio, dtype=np.float32), np.array(y_labels, dtype=np.int32)


# ==============================================================================
# 3. EXACT RP2040-COMPATIBLE LOG-MEL FEATURE EXTRACTOR
# ==============================================================================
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


# ==============================================================================
# MAIN PIPELINE
# ==============================================================================
if __name__ == "__main__":
    x_raw, y = prepare_datasets()
    print("Extracting RP2040 log-Mel spectrograms...")
    x = extract_features(x_raw)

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

    def rep_dataset():
        for i in range(200):
            yield [x_train[i:i + 1]]

    converter = tf.lite.TFLiteConverter.from_keras_model(model)
    converter.optimizations = [tf.lite.Optimize.DEFAULT]
    converter.representative_dataset = rep_dataset
    converter.target_spec.supported_ops = [tf.lite.OpsSet.TFLITE_BUILTINS_INT8]
    converter.inference_input_type = tf.int8
    converter.inference_output_type = tf.int8
    tflite_quant = converter.convert()

    export_to_c_header(tflite_quant, "voice_model_weights.h")
