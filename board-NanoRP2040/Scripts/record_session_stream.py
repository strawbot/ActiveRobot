#!/usr/bin/env python3
"""Training-clip session over the board's mic-stream: the host paces the
prompts, records the continuous 8 kHz stream, then cuts one clip per prompt.
No on-device detection, no flash writes, no upload step.

usage: record_session_stream.py <session> <outdir>
       record_session_stream.py --recut <session> <outdir>   (re-cut clips from a saved stream)
Clips: <outdir>/rec_<word>_<NN>.raw, NN = session*3 + take (3 takes of the 9
words, the same naming the flash recorder used). Also saves the whole stream
as <outdir>/session_<S>.raw plus the prompt times, so clips can be re-cut.
Words with no detected speech are listed at the end.
"""
import sys, os, json
import numpy as np
from mic_stream import MicStream, FS
from curate_real_clips import speech_segment

WORDS = ["stop", "go", "left", "right", "back", "sleep", "fast", "play", "off"]
TAKES = 3
LEAD_S = 2.0        # quiet before the first prompt (also the noise-floor check)
PERIOD_S = 2.6      # time allotted per word
PREROLL_S = 0.32    # what the flash recorder kept before the onset
TAIL_S = 0.45      # soft word endings (the "st" of fast) fall under the speech threshold early
MIN_REACTION_S = 0.25  # speech starting sooner than this after a prompt answers the previous one


def banner(text, colour):
    print("\033[2J\033[H\n\n\033[1;%sm   %s   \033[0m\n" % (colour, text), flush=True)


def main():
    if sys.argv[1] == "--recut":
        session, outdir = int(sys.argv[2]), sys.argv[3]
        x = np.fromfile(os.path.join(outdir, f"session_{session}.raw"), dtype="<i2")
        prompts = json.load(open(os.path.join(outdir, f"session_{session}_prompts.json")))
        return cut(x, prompts, session, outdir)
    session, outdir = int(sys.argv[1]), sys.argv[2]
    os.makedirs(outdir, exist_ok=True)
    queue = [(w, t) for t in range(TAKES) for w in WORDS]      # (word, take)
    prompts = []        # (word, take, start sample)
    pcm = []            # list of int16 frames
    n = 0               # samples received

    print("[host] starting stream (board reboots on open, ~4 s)...", flush=True)
    with MicStream() as ms:
        banner("SILENCE - do not speak yet", "44;37")
        pos = 0         # next queue entry to prompt
        next_at = int(LEAD_S * FS)
        end_at = None
        for fr in ms.frames():
            pcm.append(fr); n += len(fr)
            if n >= next_at and pos < len(queue):
                w, t = queue[pos]
                prompts.append((w, t, n)); pos += 1
                banner(">>>  SAY:  %s  <<<" % w.upper(), "42;30")
                next_at = n + int(PERIOD_S * FS)
                if pos == len(queue):
                    end_at = n + int((PERIOD_S + 0.8) * FS)
            if end_at is not None and n >= end_at:
                break
        banner("DONE - stop speaking", "44;37")
        lost, bad = ms.lost, ms.bad
    x = np.concatenate(pcm)

    floor = float(np.sqrt(np.mean(x[:int(LEAD_S * FS * 0.9)].astype(float) ** 2)))
    print(f"[host] {len(x)/FS:.1f} s streamed, {lost} frames lost, {bad} bad; room rms {floor:.0f}", flush=True)
    x.tofile(os.path.join(outdir, f"session_{session}.raw"))
    json.dump(prompts, open(os.path.join(outdir, f"session_{session}_prompts.json"), "w"))
    if lost:
        print(f"[host] WARNING: {lost} frames dropped -- clips near them hold silence", flush=True)
    cut(x, prompts, session, outdir)


def cut(x, prompts, session, outdir):
    failed = []
    for i, (w, t, s0) in enumerate(prompts):
        s1 = prompts[i + 1][2] if i + 1 < len(prompts) else s0 + int(PERIOD_S * FS)
        seg_x = x[s0:s1 + int(0.8 * FS)].astype(float)
        seg_x -= np.median(seg_x)
        seg_x[:int(MIN_REACTION_S * FS)] = 0
        seg, _ = speech_segment(seg_x)
        name = f"rec_{w}_{session*3 + t:02d}.raw"
        if seg is None:
            print(f"{name:18s} NO SPEECH", flush=True); failed.append(w); continue
        on, off = s0 + seg[0] * 80, s0 + seg[1] * 80
        a, b = max(0, on - int(PREROLL_S * FS)), min(len(x), off + int(TAIL_S * FS))
        clip = x[a:b]
        pk = int(np.abs(clip.astype(int)).max())
        flags = ""
        if seg[0] * 80 > (s1 - s0): flags += "  <-- late: spoken after the next prompt"
        if pk < 4000: flags += "  <-- LOW"
        if int((np.abs(clip.astype(int)) >= 32767).sum()) > 20: flags += "  <-- CLIPPING"
        clip.tofile(os.path.join(outdir, name))
        print(f"{name:18s} {len(clip)/FS:4.2f}s peak {pk:6d}{flags}", flush=True)
    if failed:
        print(f"[host] no speech for: {', '.join(failed)} -- record them in another session", flush=True)
    print("[host] session done", flush=True)


if __name__ == "__main__":
    main()
