#!/usr/bin/env python3
"""Board-vs-trainer feature check. Streams the board's audio while it runs its
own recognizer, prompts words like test_board_live.py, and for every window the
board hands its model also receives that window's int8 spectrogram. Then, for
each window, finds the matching audio and computes the trainer's features for
it, and reports how the two differ and what the INT8 model says about each.

usage: compare_features.py [rounds=2] [out.npz]
"""
import os, sys, random, time
import numpy as np
from mic_stream import MicStream, FS
import voice_features as vf

WORDS = ["stop", "go", "left", "right", "back", "sleep", "fast", "play", "off"]
CLASSES = WORDS + ["unknown", "silence"]
PERIOD_S = 3.2
WIN = vf.HOP_SIZE * (vf.NUM_FRAMES - 1) + vf.FFT_SIZE        # 7808 samples span 60 frames


def banner(text, colour):
    print("\033[2J\033[H\n\n\033[1;%sm   %s   \033[0m\n" % (colour, text), flush=True)


def host_features(x, start):
    seg = np.zeros(vf.NUM_FRAMES * vf.HOP_SIZE + vf.FFT_SIZE, np.float32)
    part = x[max(start, 0):start + WIN].astype(np.float32) / 32768.0
    seg[:len(part)] = part
    return vf.extract_features(seg[None])[0, :, :, 0]


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 2
    out = sys.argv[2] if len(sys.argv) > 2 else "compare_features.npz"
    order = []
    for _ in range(rounds):
        r = WORDS[:]; random.shuffle(r); order += r

    pcm, prompts, n = [], [], 0
    with MicStream() as ms:
        banner("SILENCE - do not speak yet (calibrating, ~8 s)", "44;37")
        os.write(ms.fd, b"5 dtmf-calibrate\r\n")
        gen = ms.frames()
        for fr in gen:
            pcm.append(fr); n += len(fr)
            if n >= 7 * FS: break
        pos, next_at, end_at = 0, n, None
        for fr in gen:
            pcm.append(fr); n += len(fr)
            if pos < len(order) and n >= next_at:
                prompts.append((order[pos], n)); pos += 1
                banner(">>>  SAY:  %s  <<<" % order[pos - 1].upper(), "42;30")
                next_at = n + int(PERIOD_S * FS)
                if pos == len(order): end_at = n + int((PERIOD_S + 1.5) * FS)
            if end_at and n >= end_at: break
        banner("DONE - keep quiet a moment", "44;37")
        t_end = n + int(2.5 * FS)              # let the last windows' rows arrive
        for fr in gen:
            pcm.append(fr); n += len(fr)
            if n >= t_end: break
        specs, lines, lost = list(ms.specs), list(ms.lines), ms.lost
    x = np.concatenate(pcm)
    print(f"[host] {len(x)/FS:.1f} s, {lost} frames lost, {len(specs)} windows with spectrograms, "
          f"{sum('heard' in l for _, l in lines)} 'heard' lines, {sum('dropped' in l for _, l in lines)} dropped", flush=True)

    import tensorflow as tf
    it = tf.lite.Interpreter(model_path="voice_model.tflite"); it.allocate_tensors()
    ii, oo = it.get_input_details()[0], it.get_output_details()[0]
    sc, zp = ii["quantization"]

    def model(f):
        it.set_tensor(ii["index"], np.clip(np.round(f[None, :, :, None] / sc + zp), -128, 127).astype(np.int8))
        it.invoke()
        return CLASSES[int(np.argmax(it.get_tensor(oo["index"])[0]))]

    rows, diffs, all_dev, all_host = [], [], [], []
    for wseq, spec in specs:
        dev = spec.astype(np.float32)
        best = None
        for end in range(wseq * vf.HOP_SIZE - 256, wseq * vf.HOP_SIZE + 384, 8):
            start = end - WIN
            if start < 0 or end > len(x): continue
            h = host_features(x, start)
            err = float(np.mean(np.abs(h - dev)))
            if best is None or err < best[0]: best = (err, end, h)
        if best is None: continue
        err, end, h = best
        start = end - WIN
        prompt = next((w for w, t in reversed(prompts) if t <= start + int(0.3 * FS)), "?")
        rows.append((prompt, model(dev), model(h), err, end - wseq * vf.HOP_SIZE))
        diffs.append(h - dev); all_dev.append(dev); all_host.append(h)
    print("\nprompt  board-features->model  trainer-features->model   mean|diff|  offset")
    for p, d, h, e, o in rows:
        print(f"{p:7s} {d:10s} {'' if d != p else '(ok)':5s}  {h:10s} {'' if h != p else '(ok)':5s}   {e:7.2f}   {o:+d}")
    if rows:
        print(f"\nmodel right on board features:   {sum(r[0] == r[1] for r in rows)}/{len(rows)}")
        print(f"model right on trainer features: {sum(r[0] == r[2] for r in rows)}/{len(rows)}")
        D, DV, H = np.array(diffs), np.array(all_dev), np.array(all_host)
        print(f"overall mean |trainer - board| {np.abs(D).mean():.1f}   (feature range +-128)")
        loud = np.abs(H).mean(axis=2) > np.median(np.abs(H).mean(axis=2))
        print("mean (trainer - board) per mel bin :", np.round(D.mean(axis=(0, 1)), 1).tolist())
        print("mean |diff| quiet frames / loud frames: %.1f / %.1f" % (np.abs(D)[~loud].mean(), np.abs(D)[loud].mean()))
        print("per-frame offset (trainer - board), mean over bins and windows, frames 0..59:")
        print(np.round(D.mean(axis=(0, 2)), 0).astype(int).tolist())
    np.savez(out, x=x, prompts=np.array([(w, t) for w, t in prompts], dtype=object), lines=np.array(lines, dtype=object),
             specs=np.array([s for _, s in specs]), spec_seq=np.array([q for q, _ in specs]))
    print("saved", out)


if __name__ == "__main__":
    main()
