#!/usr/bin/env python3
"""Live adaptive trainer: prompts a word, you say it, the model that is
running on the host (same net and bit-exact features as the board) answers
FIRST, then learns from the clip it was just handed. The accuracy shown is
therefore honest -- every clip is scored before the model has seen it.

    live_trainer.py                    live session with the board (mic-stream)
    live_trainer.py --simulate DIR     replay rec_<word>_<NN>.raw clips as if live (no board)

Keys (terminal):  x  discard the last clip (not scored, not learned, weights
                     restored if it was the latest update)
                  q  stop, review the clips the models got wrong (discard your own mistakes), save, export
Weak words are prompted more often. The board's own answer (voice: heard "X")
is shown next to the host's when the board's recogniser is running.

Start model: live_out/voice_model_live.keras if a previous session left one,
else voice_model.keras (written by train_and_export_voice.py). Replay data:
the curated real clips, every kept live clip (real_recordings_live/) and the
synthetic slice in voice_replay.npz, so adapting does not forget unknown/silence.
Nothing is deployed: the board gets live_out/voice_model_weights.h only when
you copy it to ../src/ and flash.
"""
import os, sys, json, time, glob, random, select, argparse, threading
os.environ.setdefault("TF_CPP_MIN_LOG_LEVEL", "2")
import numpy as np
import tensorflow as tf
import train_and_export_voice as T
from device_features import features_float
from curate_real_clips import speech_segment

WORDS, CLASSES = T.TARGET_WORDS, T.ALL_CLASSES
FS = 8000
LEAD_S, CAL_S = 2.0, 8.0      # silence before the first prompt (CAL_S when the board needs its tone calibration)
PERIOD_S = 2.4                # time allotted per word
BOARD_WAIT_S = 0.7            # the board answers ~1.3 s after the onset
MIN_REACTION_S = 0.25         # speech sooner than this after a prompt answers the previous one
PREROLL_S, TAIL_S = 0.32, 0.45
HERE = os.path.dirname(os.path.abspath(__file__))
LIVE_DIR = os.path.join(HERE, "real_recordings_live")
OUT_DIR = os.path.join(HERE, "live_out")


class Adapter:
    """The model, its replay pool and the online update. Synchronous; the live
    loop runs learn() on a worker thread and serialises with `lock`."""

    def __init__(self, model_path, replay_npz, clip_dirs, lr=3e-4, steps=8, pool_copies=10, seed=0):
        self.model = tf.keras.models.load_model(model_path)
        for l in self.model.layers:
            if isinstance(l, tf.keras.layers.BatchNormalization):
                l.trainable = False      # batch statistics from 1-clip updates would only add noise
        self.model.compile(tf.keras.optimizers.Adam(lr),
                           loss=tf.keras.losses.SparseCategoricalCrossentropy(from_logits=True))
        r = np.load(replay_npz)
        self.sx, self.sy = r["x"], r["y"]
        self.steps, self.pool_copies = steps, pool_copies
        self.rng = np.random.default_rng(seed)
        self.lock = threading.Lock()
        self.orig = {}       # src id -> (window, label)  every real clip the model may learn from
        self.pool = {}       # src id -> (features [K,60,20,1], labels [K])
        self.stack = []      # (src id, weights before its update), newest last
        for d in clip_dirs:
            for path in sorted(glob.glob(os.path.join(d, "rec_*.raw"))):
                word = os.path.basename(path)[4:-4].rsplit("_", 1)[0]
                if word in WORDS or word == "unknown":
                    self._add(path, T.clip_to_window(np.fromfile(path, dtype="<i2"), len(self.orig) + 7), CLASSES.index(word))
        print(f"[adapt] {len(self.orig)} replay clips, {len(self.sx)} synthetic replay samples", flush=True)

    def _add(self, src, window, label):
        self.orig[src] = (window, label)
        raw, y = T.augment_real(window[None], [label], self.pool_copies, self.rng)
        self.pool[src] = (features_float(raw), y)

    def predict(self, window):
        with self.lock:
            return self.model(features_float(window[None]), training=False).numpy()[0]

    def probs(self, window):
        z = self.predict(window); e = np.exp(z - z.max())
        return e / e.sum()

    def learn(self, src, window, label):
        self._add(src, window, label)
        self._fit(src, [src], self.steps)

    def learn_many(self, items, steps):
        """items: [(src, window, label)] -- e.g. one quiet-watch's worth of false triggers."""
        for src, window, label in items:
            self._add(src, window, label)
        self._fit(items[0][0], [s for s, _, _ in items], steps)

    def _fit(self, tag, srcs, steps):
        own_x = np.concatenate([self.pool[s][0] for s in srcs]); own_y = np.concatenate([self.pool[s][1] for s in srcs])
        others = [k for k in self.pool if k not in srcs]
        with self.lock:
            self.stack.append((tag, self.model.get_weights()))
            del self.stack[:-5]
            for _ in range(steps):
                a = self.rng.choice(len(own_x), min(16, len(own_x)), replace=False)
                parts_x, parts_y = [own_x[a]], [own_y[a]]
                if others:
                    ks = self.rng.choice(len(others), 32)
                    for k in ks:
                        px, py = self.pool[others[k]]
                        j = self.rng.integers(len(px)); parts_x.append(px[j:j + 1]); parts_y.append(py[j:j + 1])
                b = self.rng.choice(len(self.sx), 16, replace=False)
                parts_x.append(self.sx[b]); parts_y.append(self.sy[b])
                self.model.train_on_batch(np.concatenate(parts_x), np.concatenate(parts_y))

    def forget(self, src):
        """Discard a clip: drop it from the replay data and, if it was the latest
        update, put the weights back as they were before it."""
        with self.lock:
            if self.stack and self.stack[-1][0] == src:
                self.model.set_weights(self.stack.pop()[1])
            else:
                self.stack = [s for s in self.stack if s[0] != src]
        self.orig.pop(src, None); self.pool.pop(src, None)

    def export(self, outdir):
        os.makedirs(outdir, exist_ok=True)
        with self.lock:
            self.model.save(os.path.join(outdir, "voice_model_live.keras"))
            wins = np.array([w for w, _ in self.orig.values()], np.float32)
            y = np.array([l for _, l in self.orig.values()])
            feats = features_float(wins)
            tfl = T.quantize_model(self.model, self.sx[:100], feats)
        acc8 = float(np.mean(T.int8_predict(tfl, feats) == y))
        open(os.path.join(outdir, "voice_model.tflite"), "wb").write(tfl)
        T.export_to_c_header(tfl, os.path.join(outdir, "voice_model_weights.h"))
        print(f"[export] INT8 accuracy on all {len(y)} real clips: {acc8:.1%}  -> {outdir}/voice_model_weights.h", flush=True)


def cut_clip(x, s0, period, min_peak):
    """Cut the word out of x[s0 : s0+period]. Returns (clip int16, None) or (None, reason)."""
    seg_x = x[s0:s0 + int(period * FS)].astype(float)
    seg_x -= np.median(seg_x)
    seg_x[:int(MIN_REACTION_S * FS)] = 0
    seg, _ = speech_segment(seg_x)
    if seg is None:
        return None, "no speech"
    on, off = seg[0] * 80, seg[1] * 80
    if off >= len(seg_x) - 160:
        return None, "word ran past the window"
    a, b = max(0, s0 + on - int(PREROLL_S * FS)), min(len(x), s0 + off + int(TAIL_S * FS))
    clip = x[a:b]
    peak = int(np.abs(clip.astype(int)).max())
    if peak < min_peak:
        return None, f"too quiet (peak {peak})"
    return clip, None


class Stats:
    def __init__(self):
        self.res = []        # dicts: word, pred, board, ok, src, live (False once discarded)

    def live(self): return [r for r in self.res if r["live"]]

    def line(self):
        L = self.live()
        if not L: return "no scored clips yet"
        last = L[-20:]
        s = f"last {len(last)}: {sum(r['ok'] for r in last)}/{len(last)} ({100*sum(r['ok'] for r in last)//len(last)}%)   total {sum(r['ok'] for r in L)}/{len(L)}"
        B = [r for r in L if r["board"] is not None]
        if B: s += f"   board {sum(r['board'] == r['word'] for r in B)}/{len(B)}"
        return s

    def per_word(self):
        out = []
        for w in WORDS:
            L = [r for r in self.live() if r["word"] == w]
            out.append(f"{w} {sum(r['ok'] for r in L)}/{len(L)}")
        return "  ".join(out)

    def weakness(self, w):
        L = [r for r in self.live() if r["word"] == w][-6:]
        return 1.0 if not L else 1.0 - sum(r["ok"] for r in L) / len(L)


FOCUS = []       # --focus WORD[,WORD..]: half of all prompts come from these words (e.g. the weak ones)


def pick_word(stats, prev):
    f = [w for w in FOCUS if w != prev]
    if f and random.random() < 0.5: return random.choice(f)
    ws = [(w, 1.0 + 3.0 * stats.weakness(w)) for w in WORDS if w != prev]
    return random.choices([w for w, _ in ws], [p for _, p in ws])[0]


def simulate(ad, clips_dir, rounds):
    paths = sorted(glob.glob(os.path.join(clips_dir, "rec_*.raw")))
    items = []
    for p in paths:
        w = os.path.basename(p)[4:-4].rsplit("_", 1)[0]
        items.append((p, w, T.clip_to_window(np.fromfile(p, dtype="<i2"), 99)))
    static = tf.keras.models.clone_model(ad.model); static.set_weights(ad.model.get_weights())
    sx = features_float(np.array([i[2] for i in items]))
    sp = np.argmax(static(sx, training=False).numpy(), axis=1)
    sy = np.array([CLASSES.index(i[1]) for i in items])
    print(f"[sim] {len(items)} clips; frozen start model: {int(np.sum(sp == sy))}/{len(sy)} ({100*np.mean(sp == sy):.0f}%)")
    random.shuffle(items)
    st, hits, n = Stats(), [], 0
    for r in range(rounds):
        for p, w, win in random.sample(items, len(items)) if r else items:
            n += 1
            pred = CLASSES[int(np.argmax(ad.predict(win)))]
            st.res.append(dict(word=w, pred=pred, board=None, ok=pred == w, src=f"s{n}", live=True))
            hits.append(pred == w)
            ad.learn(f"s{n}", win, CLASSES.index(w))
            if n % 9 == 0:
                print(f"[sim] after {n:3d} clips: last 18 {sum(hits[-18:])}/18   total {sum(hits)}/{n}", flush=True)
    for r in range(rounds):
        seg = hits[r * len(items):(r + 1) * len(items)]
        print(f"[sim] pass {r + 1}: {sum(seg)}/{len(seg)} ({100*np.mean(seg):.0f}%)  (frozen model {100*np.mean(sp == sy):.0f}%)")
    print("[sim]", st.per_word())


# ---------------------------------------------------------------- live session

def draw(word, st, note, learned, board_on):
    print("\033[2J\033[H")
    if word:
        print("\n\033[1;42;30m   >>>  SAY:  %s  <<<   \033[0m\n" % word.upper())
    else:
        print("\n\033[1;44;37m   SILENCE - do not speak yet   \033[0m\n")
    print("  " + note)
    print("  " + st.line())
    print("  " + st.per_word())
    print(f"  clips learned: {learned}   discarded: {sum(not r['live'] for r in st.res)}")
    print("  keys:  x discard the last clip    q stop + export\n", flush=True)


def live(ad, args):
    from mic_stream import MicStream
    import termios, tty
    os.makedirs(LIVE_DIR, exist_ok=True)
    next_no = 1 + max([int(f.rsplit("_L", 1)[1][:-4]) for f in glob.glob(os.path.join(LIVE_DIR, "rec_*_L*.raw"))] + [0])
    stamp = time.strftime("%Y%m%d_%H%M%S")
    buf = np.zeros(FS * 3600, np.int16)
    n = 0
    st = Stats()
    pends = []                         # prompts waiting to be scored (the board answers after the next prompt is up)
    learned, prev, word = 0, None, None
    note = ""
    jobs, busy = [], threading.Event()
    log = []
    specs_by_prompt = {}               # prompt number -> the board's own int8 windows that arrived for it
    n_prompts = 0

    def worker():
        while True:
            if not jobs:
                time.sleep(0.05); continue
            job = jobs.pop(0)
            if job is None: return
            src, win, lab, rec = job
            if rec["live"]:
                ad.learn(src, win, lab)
            busy.clear()
    th = threading.Thread(target=worker, daemon=True); th.start()

    fd_in = sys.stdin.fileno() if sys.stdin.isatty() else None
    old = termios.tcgetattr(fd_in) if fd_in is not None else None
    if fd_in is not None: tty.setcbreak(fd_in)
    try:
        with MicStream() as ms:
            if args.board:
                os.write(ms.fd, b"5 dtmf-calibrate\r\n")     # the recogniser drops every window until this has run
                os.write(ms.fd, b"0 voice-arm\r\n")          # answer every word, not only after the wake name: the trainer scores raw recognition
            draw(None, st, "calibrating the board's tone detector, then prompts start" if args.board else "starting", 0, args.board)
            next_at = int((CAL_S if args.board else LEAD_S) * FS)
            lines_seen, hear = 0, []
            for fr in ms.frames():
                buf[n:n + len(fr)] = fr; n += len(fr)
                for fl, text in ms.lines[lines_seen:]:
                    import re
                    m = re.search(r'heard "(\w+)"', text)
                    if m and m.group(1).lower() not in ("silence", "unknown"): hear.append((fl * len(fr), m.group(1).lower()))
                lines_seen = len(ms.lines)
                key = os.read(fd_in, 1).decode(errors="ignore") if fd_in is not None and select.select([fd_in], [], [], 0)[0] else ""
                if key == "q": break
                if key == "x":
                    L = st.live()
                    if L:
                        r = L[-1]; r["live"] = False
                        ad.forget(r["src"])
                        for p in glob.glob(r["file"]): os.rename(p, p[:-4] + ".discarded")
                        learned -= 1; note = f"discarded the last clip ({r['word']})"
                        draw(word, st, note, learned, args.board)
                if pends and n >= pends[0]["s0"] + int((PERIOD_S + (BOARD_WAIT_S if args.board else 0)) * FS):
                    p = pends.pop(0)
                    clip, why = cut_clip(buf, p["s0"], PERIOD_S, args.min_peak)
                    if ms.lost != p["lost"]: clip, why = None, "stream dropped frames"
                    said = [w for t, w in hear if p["s0"] <= t <= p["s0"] + int((PERIOD_S + BOARD_WAIT_S) * FS)] if args.board else []
                    board = said[0] if said else None
                    specs_by_prompt[p["no"]] = [sp for _, sp in ms.specs[p["spec0"]:]]
                    if clip is None:
                        note = f"{p['word']}: not used ({why})" + (f"  board heard {board}" if board else "")
                    else:
                        win = T.clip_to_window(clip, next_no)
                        pred = CLASSES[int(np.argmax(ad.predict(win)))]
                        src = f"L{next_no:03d}"
                        file = os.path.join(LIVE_DIR, f"rec_{p['word']}_{src}.raw")
                        clip.tofile(file); next_no += 1
                        rec = dict(word=p["word"], pred=pred, board=board, ok=pred == p["word"], src=file, file=file, live=True)
                        st.res.append(rec); learned += 1
                        busy.set(); jobs.append((file, win, CLASSES.index(p["word"]), rec))
                        note = f"said {p['word'].upper():6s} host heard {pred.upper():8s} {'OK' if rec['ok'] else 'WRONG'}" + \
                               (f"   board heard {board.upper() if board else '-':6s} {'OK' if board == p['word'] else 'WRONG'}" if args.board else "")
                        log.append(dict(t=n / FS, no=p["no"], word=p["word"], host=pred, board=board, board_all=said, file=os.path.basename(file)))
                    draw(word, st, note, learned, args.board)
                if n >= next_at and not (args.max_clips and len(st.res) >= args.max_clips):
                    word = pick_word(st, prev) if prev else random.choice(WORDS)
                    prev = word
                    pends.append(dict(word=word, s0=n, lost=ms.lost, spec0=len(ms.specs), no=n_prompts)); n_prompts += 1
                    next_at = n + int(PERIOD_S * FS)
                    draw(word, st, note, learned, args.board)
                elif args.max_clips and len(st.res) >= args.max_clips and not pends:
                    break
    finally:
        if old is not None: termios.tcsetattr(fd_in, termios.TCSADRAIN, old)
    while busy.is_set(): time.sleep(0.1)
    jobs.append(None); th.join(timeout=5)
    wrong = [r for r in st.live() if not r["ok"] or (args.board and r["board"] != r["word"])]
    if wrong and fd_in is not None:
        print("\nClips where the host or the board disagreed with the prompt. If one was YOUR mistake, discard it:")
        for k, r in enumerate(wrong):
            print(f"  {k + 1}. said {r['word'].upper():6s} host {r['pred'].upper():8s} board {str(r['board']).upper():8s} {os.path.basename(r['file'])}")
        for tok in input("numbers to discard (e.g. 1 3), Enter for none: ").split():
            if tok.isdigit() and 1 <= int(tok) <= len(wrong) and wrong[int(tok) - 1]["live"]:
                r = wrong[int(tok) - 1]; r["live"] = False
                ad.forget(r["src"])
                os.rename(r["file"], r["file"][:-4] + ".discarded")
                log[:] = [e for e in log if e["file"] != os.path.basename(r["file"])]
                print("  discarded", os.path.basename(r["file"]))
    os.makedirs(OUT_DIR, exist_ok=True)
    buf[:n].tofile(os.path.join(OUT_DIR, f"stream_{stamp}.raw"))
    json.dump(log, open(os.path.join(OUT_DIR, f"session_{stamp}.json"), "w"), indent=1)
    np.savez_compressed(os.path.join(OUT_DIR, f"boardwin_{stamp}.npz"), **{f"p{k}": np.array(v, np.int8) for k, v in specs_by_prompt.items() if v})
    print("\n" + st.line()); print(st.per_word())
    ad.export(OUT_DIR)


def cut_windows(pcm):
    """[(start sample, 1 s of audio)] for every window the board's onset logic would cut from a continuous stream:
    ONSET_FRAMES loud hops, window ONSET_PREROLL hops earlier, then the rest of the window plus a 20-hop cooldown."""
    hop = T.HOP_SIZE
    hops = len(pcm) // hop
    e = ((pcm[:hops * hop].astype(np.int64).reshape(hops, hop) ** 2) >> 8).sum(axis=1)
    loud = e > T.ONSET_ENERGY
    out, h = [], 0
    while h <= hops - T.ONSET_FRAMES:
        if loud[h:h + T.ONSET_FRAMES].all():
            s = (h - T.ONSET_PREROLL - 1) * hop
            if s >= 0 and s + T.CLIP_SAMPLES <= len(pcm): out.append((s, pcm[s:s + T.CLIP_SAMPLES].copy()))
            h += 60 - T.ONSET_PREROLL + 20
        else:
            h += 1
    return out


def quiet(ad, args):
    """Quiet watch. The board keeps listening while you make ordinary noise and talk about anything EXCEPT the 9
    command words, so every window it cuts is a false trigger. Counts them (board and host model), then learns the
    windows as `unknown` so the next export triggers less on room noise and everyday speech.
    Safeguards against untraining a word: p pauses (board deaf, audio discarded) so you can speak freely, and any
    window where a command word is recognised strongly is held out of the negatives unless you opt it back in."""
    from mic_stream import MicStream
    import termios, tty, re
    stamp = time.strftime("%Y%m%d_%H%M%S")
    buf = np.zeros(FS * 3600, np.int16); n = 0
    events = []                                   # (sample, word, score): the board's non-silence answers
    segs, seg0, paused = [], None, False          # stretches of audio that count (not calibration, not paused)
    fd_in = sys.stdin.fileno() if sys.stdin.isatty() else None
    old = termios.tcgetattr(fd_in) if fd_in is not None else None
    if fd_in is not None: tty.setcbreak(fd_in)
    t0 = int(CAL_S * FS)

    def counted():
        return sum(b - a for a, b in segs) + ((n - seg0) if seg0 is not None else 0)

    try:
        with MicStream() as ms:
            def say(text):
                if args.board: os.write(ms.fd, text)
            say(b"5 dtmf-calibrate\r\n")
            say(b"0 voice-arm\r\n")                      # count raw false triggers, not only those after a (false) wake name
            lines_seen, last = 0, 0
            for fr in ms.frames():
                buf[n:n + len(fr)] = fr; n += len(fr)
                for fl, text in ms.lines[lines_seen:]:
                    m = re.search(r'heard "(\w+)" score=(\d+)', text)
                    if m and n > t0 and not paused and m.group(1).lower() not in ("silence", "unknown"):
                        events.append((n, m.group(1).lower(), int(m.group(2))))
                lines_seen = len(ms.lines)
                if seg0 is None and n > t0 and not paused: seg0 = n
                key = os.read(fd_in, 1).decode(errors="ignore") if fd_in is not None and select.select([fd_in], [], [], 0)[0] else ""
                if key == "p" and n > t0:
                    paused = not paused
                    if paused:
                        if seg0 is not None: segs.append((seg0, n)); seg0 = None
                        say(b"0 voice-listen\r\n")
                    else:
                        say(b"1 voice-listen\r\n"); seg0 = n + FS      # skip a second so the resume is not inside a window
                if key == "q" or (args.minutes and counted() > args.minutes * 60 * FS): break
                if n - last >= FS:
                    last = n
                    left = f"   ({max(0, args.minutes * 60 - counted() / FS):.0f} s left)" if args.minutes else ""
                    if n <= t0:
                        msg = "\033[1;43;30m  calibrating the tone detector -- stay SILENT  \033[0m"
                    elif paused:
                        msg = "\033[1;43;30m  PAUSED -- the board is deaf, nothing is counted or learned: speak freely.  p = resume  \033[0m"
                    else:
                        msg = "\033[1;44;97m  QUIET WATCH -- do NOT say the 9 words; talk about anything else, make noise, type, clap  \033[0m"
                    print("\033[2J\033[H\n\n" + msg + f"\n\n  {counted() / FS / 60:.1f} min counted   windows the board cut: {len(ms.specs)}   "
                          f"false triggers (a command word answered): {len(events)}{left}\n\n  p = pause (speak freely)   q = stop\n", flush=True)
            if paused: say(b"1 voice-listen\r\n")
    finally:
        if old is not None: termios.tcsetattr(fd_in, termios.TCSADRAIN, old)
    if seg0 is not None: segs.append((seg0, n))
    os.makedirs(OUT_DIR, exist_ok=True)
    report = os.path.join(OUT_DIR, f"quiet_watch_{stamp}.txt")
    def log(text=""):                    # to the screen AND appended to the report file at once, so nothing is lost to a screen clear
        print(text, flush=True)
        with open(report, "a") as f: f.write(text + "\n")
    mins = max(sum(b - a for a, b in segs) / FS / 60, 1e-9)
    wins = []
    for a, b in segs:
        wins += [(s + a, w) for s, w in cut_windows(buf[a:b])]
    probs = [ad.probs(T.clip_to_window(w, 5000 + k)) for k, (_, w) in enumerate(wins)]
    preds = [CLASSES[int(np.argmax(p))] for p in probs]
    host_fp = [k for k, p in enumerate(preds) if p not in ("silence", "unknown")]
    # What the board said for each window: its answer arrives ~1 s after the window starts.
    board_for = {}
    for e, w, sc in events:
        ks = [k for k, (s, _) in enumerate(wins) if s + int(0.8 * FS) <= e]
        if ks and e - wins[ks[-1]][0] < 3 * FS: board_for[ks[-1]] = (w, sc)
    log(f"\nQuiet watch: {mins:.1f} min counted, {len(wins)} windows cut from the stream (the board cut {len(ms.specs)})")
    log(f"  board false triggers: {len(events)}   = {len(events) / mins:.1f} per minute   {dict(zip(*np.unique([w for _, w, _ in events], return_counts=True)))}")
    log(f"  host model false triggers on the same windows: {len(host_fp)}   = {len(host_fp) / mins:.1f} per minute")
    if events: log("  board margins:", sorted(s for _, _, s in events))
    buf[:n].tofile(os.path.join(OUT_DIR, f"quiet_stream_{stamp}.raw"))
    log(f"  report: {report}")
    if args.measure or not wins: return
    # A window where a command word is recognised STRONGLY may really be a command said by mistake: teaching it as
    # `unknown` would untrain that word. Those are held out unless the user opts them back in.
    strong = [k for k in range(len(wins))
              if (preds[k] in WORDS and probs[k].max() >= args.strong) or (k in board_for and board_for[k][1] >= args.strong_margin)]
    keep = set(range(len(wins))) - set(strong)
    log(f"  {len(strong)} windows are held out of the negatives: a command word was recognised strongly "
          f"(host p>={args.strong} or board margin>={args.strong_margin})")
    if strong and fd_in is not None:
        print("Held out. If one of these was really just noise (you did NOT say a command word), add it back:")
        for j, k in enumerate(strong):
            b = f"   board {board_for[k][0].upper()}:{board_for[k][1]}" if k in board_for else ""
            print(f"  {j + 1}. t={wins[k][0] / FS:6.1f} s  host {preds[k].upper()} p={probs[k].max():.2f}{b}")
        for tok in input("numbers to learn as noise anyway (or 'all'), Enter for none: ").split():
            if tok == "all": keep.update(strong)
            elif tok.isdigit() and 1 <= int(tok) <= len(strong): keep.add(strong[int(tok) - 1])
    os.makedirs(LIVE_DIR, exist_ok=True)
    next_q = 1 + max([int(f.rsplit("_Q", 1)[1][:-4]) for f in glob.glob(os.path.join(LIVE_DIR, "rec_unknown_Q*.raw"))] + [0])
    items = []
    for k in sorted(keep):
        file = os.path.join(LIVE_DIR, f"rec_unknown_Q{next_q:03d}.raw"); next_q += 1
        wins[k][1].tofile(file)
        items.append((file, T.clip_to_window(wins[k][1], next_q), CLASSES.index("unknown")))
    log(f"\nLearning {len(items)} quiet windows as unknown ...")
    if not items: return
    ad.learn_many(items, steps=min(200, 8 * max(1, len(items) // 4)))
    after = [CLASSES[int(np.argmax(ad.predict(w)))] for _, w, _ in items]
    log(f"  host false triggers on those windows now: {sum(p not in ('silence', 'unknown') for p in after)} of {len(items)}")
    ad.export(OUT_DIR)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--simulate", metavar="DIR")
    ap.add_argument("--model", default=None)
    ap.add_argument("--replay", default=os.path.join(HERE, "voice_replay.npz"))
    ap.add_argument("--clips", nargs="*", default=[os.path.join(HERE, "real_recordings_curated"), LIVE_DIR],
                    help="folders of rec_<word>_<id>.raw clips to replay")
    ap.add_argument("--lr", type=float, default=3e-4)
    ap.add_argument("--steps", type=int, default=8)
    ap.add_argument("--rounds", type=int, default=2, help="simulate: passes over the clips")
    ap.add_argument("--quiet", action="store_true",
                    help="quiet watch: you say none of the 9 words, so every window the board cuts is a false trigger; "
                         "counts them and (unless --measure) learns them as `unknown`")
    ap.add_argument("--minutes", type=float, default=0, help="quiet: stop by itself after this long (0 = until q)")
    ap.add_argument("--strong", type=float, default=0.8, help="quiet: host probability of a command word at/above which a window is held out of the negatives")
    ap.add_argument("--strong-margin", type=int, default=30, help="quiet: board margin at/above which a window is held out")
    ap.add_argument("--measure", action="store_true", help="quiet: only count false triggers, learn and save nothing")
    ap.add_argument("--focus", metavar="WORD", help="live: half of the prompts come from these words, comma separated (e.g. back,right,fast,play)")
    ap.add_argument("--no-board", dest="board", action="store_false")
    ap.add_argument("--min-peak", type=int, default=3500)
    ap.add_argument("--max-clips", type=int, default=0)
    ap.add_argument("--seed", type=int, default=0)
    args = ap.parse_args()
    random.seed(args.seed)
    global FOCUS
    FOCUS = [w for w in (args.focus or '').split(',') if w]
    model = args.model or next(p for p in [os.path.join(OUT_DIR, "voice_model_live.keras"), os.path.join(HERE, "voice_model.keras")]
                               if os.path.exists(p))
    print("[adapt] starting from", model, flush=True)
    ad = Adapter(model, args.replay, args.clips, lr=args.lr, steps=args.steps, seed=args.seed)
    if args.simulate: simulate(ad, args.simulate, args.rounds)
    elif args.quiet: quiet(ad, args)
    else: live(ad, args)


if __name__ == "__main__":
    main()
