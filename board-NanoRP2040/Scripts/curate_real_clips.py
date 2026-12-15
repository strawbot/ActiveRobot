"""Build real_recordings_curated/ from real_recordings/ using the user's
by-ear review (LABELS below): drop 'noise' clips, keep 'word' clips as-is,
and for 'other' clips (speech preceded by a button-click/noise burst) crop to
the main speech segment, keeping 0.2 s of pre-roll for the noise-floor
estimate the trainer takes from the clip start."""
import glob, os, sys
import numpy as np

SRC, DST, FS = "real_recordings", "real_recordings_curated", 8000
LABELS = """
back_00 n,back_01 o,back_02 o,back_03 w,fast_00 w,fast_01 o,fast_02 o,go_00 n,go_01 o,go_02 w,go_03 w,
left_00 n,left_01 w,left_02 w,left_03 w,off_00 o,off_01 w,off_02 o,play_00 o,play_01 w,play_02 w,
right_00 n,right_01 o,right_02 w,right_03 w,sleep_00 n,sleep_01 o,sleep_02 w,sleep_03 w,
stop_00 n,stop_01 n,stop_02 w,stop_03 w,
back_12 w,back_13 w,fast_12 w,fast_13 n,go_12 w,go_13 w,left_12 w,left_13 w,off_12 w,off_13 w,play_12 n,play_13 w,
right_12 w,right_13 n,sleep_12 w,sleep_13 w,stop_12 w,stop_13 n,stop_14 n,
fast_14 n,go_14 n,left_14 n,back_14 n,off_14 n,play_14 n,right_14 n,sleep_14 n,
back_15 w,back_16 w,back_17 w,fast_15 w,fast_16 w,fast_17 w,go_15 w,go_16 w,go_17 w,left_15 w,left_16 w,left_17 w,
off_15 w,off_16 w,off_17 w,play_15 w,play_16 w,play_17 w,right_15 w,right_16 w,right_17 w,sleep_15 w,sleep_16 w,sleep_17 w,
stop_15 w,stop_16 w,stop_17 w,
back_18 w,back_19 w,back_20 w,fast_18 w,fast_19 w,fast_20 w,go_18 w,go_19 w,go_20 w,left_18 w,left_19 w,left_20 w,off_18 w,off_19 w,off_20 w,play_18 w,play_19 w,play_20 w,right_18 w,right_19 w,right_20 w,sleep_18 w,sleep_19 w,sleep_20 w,stop_18 w,stop_19 w,stop_20 w,
back_21 w,back_22 w,back_23 w,fast_21 w,fast_22 w,fast_23 w,go_21 w,go_22 w,go_23 w,left_21 w,left_22 w,left_23 w,off_21 w,off_22 w,off_23 w,play_21 w,play_22 w,play_23 w,right_21 w,right_22 w,right_23 w,sleep_21 w,sleep_22 w,sleep_23 w,stop_21 w,stop_22 w,stop_23 w,
back_24 w,back_25 w,back_26 w,fast_24 w,fast_25 n,fast_26 w,go_24 w,go_25 w,go_26 w,left_24 w,left_25 w,left_26 w,off_24 w,off_25 w,off_26 w,play_24 w,play_25 w,play_26 w,right_24 w,right_25 n,right_26 w,sleep_24 w,sleep_25 w,sleep_26 w,stop_24 w,stop_25 w,stop_26 w"""
LAB = dict(t.split() for t in LABELS.replace("\n", "").split(",") if t.strip())

def fix_splice(pcm):
    """Old voice_record.c appended the onset hop a second time after the 320 ms
    preroll (the ring's newest slot already held it) -- a repeated 128-sample
    hop = a click at exactly 320 ms. Delete the repeat (fixed in firmware)."""
    if len(pcm) > 2688 and np.array_equal(pcm[2432:2560], pcm[2560:2688]):
        return np.concatenate([pcm[:2560], pcm[2688:]])
    return pcm

def speech_segment(x, hop=80, min_ms=90, gap_ms=120):
    """Main speech burst: threshold the 10 ms RMS envelope at 4x the clip's
    median, merge segments closer than gap_ms, drop bursts shorter than min_ms
    (button clicks), keep the one with the most energy."""
    n = len(x) // hop
    r = np.sqrt(np.mean(x[:n * hop].reshape(n, hop) ** 2, axis=1))
    on = r > 4 * np.median(r) + 1
    segs, i = [], 0
    while i < n:
        if on[i]:
            j = i
            while j < n and on[j]: j += 1
            segs.append([i, j]); i = j
        else: i += 1
    merged = []
    for s in segs:
        if merged and (s[0] - merged[-1][1]) * hop * 1000 / FS < gap_ms: merged[-1][1] = s[1]
        else: merged.append(s)
    cand = [s for s in merged if (s[1] - s[0]) * hop * 1000 / FS >= min_ms]
    if not cand: return None, merged
    # First burst that carries a real share of the loudest burst's energy:
    # recorder captures that never saw a clean offset also hold the NEXT word.
    e = [r[s[0]:s[1]].sum() for s in cand]
    best = next(s for s, v in zip(cand, e) if v >= 0.4 * max(e))
    return best, merged

def main():
    os.makedirs(DST, exist_ok=True)
    for f in glob.glob(f"{DST}/*.raw"): os.remove(f)
    for path in sorted(glob.glob(f"{SRC}/rec_*.raw")):
        name = os.path.basename(path)[4:-4]
        lab = LAB[name]
        if lab == "n" or name == "off_00": continue   # off_00: two separate speech bursts, ambiguous
        pcm = fix_splice(np.fromfile(path, dtype="<i2"))
        if lab == "o":
            x = pcm.astype(float) - np.median(pcm)
            seg, allseg = speech_segment(x)
            if seg is None: print(name, "NO SPEECH SEGMENT", allseg); continue
            a = max(0, seg[0] * 80 - int(0.2 * FS)); b = min(len(pcm), seg[1] * 80 + int(0.1 * FS))
            print(f"{name}: segs {[(s[0]*10, s[1]*10) for s in allseg]} ms -> keep {a*1000//FS}-{b*1000//FS} ms")
            pcm = pcm[a:b]
        pcm.tofile(f"{DST}/rec_{name}.raw")
    print(len(glob.glob(f"{DST}/*.raw")), "clips written")


if __name__ == "__main__":
    main()
