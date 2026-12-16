#!/usr/bin/env python3
"""Prompted accuracy test of the model running ON the board.

usage: test_board_live.py [rounds=2]
Prompts each of the 10 words (the wake name included) `rounds` times in random order, 3.2 s apart, and
scores the board's own 'voice: heard "<word>" score=<margin>' reports against the prompt.
A report counts for the prompt shown when it arrived; a prompt with no report
is a miss ('none'), a report of silence/unknown is what it says.
"""
import os, re, sys, time, random, select, termios
from collections import Counter, defaultdict

PORT = "/dev/cu.usbmodemActiveRobotF101"
WORDS = ["stop", "go", "left", "right", "back", "sleep", "fast", "play", "off", "marvin"]
PERIOD = 3.2


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 2
    order = []
    for _ in range(rounds):
        r = WORDS[:]; random.shuffle(r); order += r
    fd = os.open(PORT, os.O_RDWR | os.O_NOCTTY)
    a = termios.tcgetattr(fd)
    a[0] &= ~(termios.IXON | termios.IXOFF | termios.IXANY | termios.ICRNL | termios.INLCR)
    a[1] &= ~termios.OPOST
    a[3] &= ~(termios.ICANON | termios.ECHO | termios.ISIG | termios.IEXTEN)
    a[6][termios.VMIN] = 0; a[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, a)
    buf = b""

    def pump(sec):
        nonlocal buf
        got = []
        end = time.time() + sec
        while time.time() < end:
            r, _, _ = select.select([fd], [], [], 0.05)
            if r: buf += os.read(fd, 1024)
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                m = re.search(r'(heard|unsure) "(\w+)" score=(\d+)', line.decode(errors="replace"))
                if m: got.append((("" if m.group(1) == "heard" else "~") + ("silence" if m.group(2).lower() == "unknown" else m.group(2).lower()), int(m.group(3))))   # names are in capitals; score = confidence margin; "~word" = ignored as unsure
        return got

    print("\033[2J\033[H\n\n\033[1;44;37m   SILENCE - do not speak yet (calibrating, ~12 s)   \033[0m\n", flush=True)
    pump(4.5)                        # board reboots on open
    # The recognizer drops every window while a DTMF tone looks present, and
    # the tone detector is only meaningful after a quiet-room calibration, which
    # does not survive the reboot -- so calibrate here, while nobody speaks.
    os.write(fd, b"5 dtmf-calibrate\r\n")
    os.write(fd, b"0 voice-arm\r\n")   # this test scores raw recognition of each word; test_board_armed.py covers the wake name
    pump(7.0)
    results = []
    for w in order:
        print("\033[2J\033[H\n\n\033[1;42;30m   >>>  SAY:  %s  <<<   \033[0m\n" % w.upper(), flush=True)
        heard = pump(PERIOD)
        results.append((w, heard))
    heard = pump(1.5)
    if heard: results[-1][1].extend(heard)
    os.close(fd)
    margins = {"right word (a prompt's right answer)": [], "wrong or stray answer": [], "unsure (filtered out)": []}
    for w, h in results:
        right_seen = False
        for x, sc in h:
            if x == w and not right_seen: margins["right word (a prompt's right answer)"].append(sc); right_seen = True
            elif x.startswith("~"): margins["unsure (filtered out)"].append(sc)
            elif x != "silence": margins["wrong or stray answer"].append(sc)

    print("\033[2J\033[H")
    out = []
    def say(text=""):                    # to the screen and to live_out/, so the next screen clear cannot lose it
        print(text); out.append(text)
    conf = defaultdict(Counter); ok = 0
    for w, hs in results:
        h = [x for x, _ in hs]
        non_sil = [x for x in h if x != "silence" and not x.startswith("~")]
        got = non_sil[0] if non_sil else ("silence" if h else "none")
        if w in non_sil: got = w
        conf[w][got] += 1; ok += got == w
        say(f"{w:6s} -> {', '.join(f'{x}:{sc}' for x, sc in hs) if hs else '(nothing)'}")
    say(f"\nBOARD ACCURACY: {ok}/{len(results)}")
    for w in WORDS:
        say(f"  {w:6s} {conf[w][w]}/{sum(conf[w].values())}   wrong: {dict((k, v) for k, v in conf[w].items() if k != w)}")
    say("\nconfidence margin (top minus runner-up logit, INT8 units) by kind of answer:")
    for k, v in margins.items():
        say(f"  {k}: n={len(v)}  sorted {sorted(v)}")
    d = os.path.join(os.path.dirname(os.path.abspath(__file__)), "live_out"); os.makedirs(d, exist_ok=True)
    path = os.path.join(d, time.strftime("word_test_%Y%m%d_%H%M%S.txt")); open(path, "w").write("\n".join(out) + "\n"); print("saved", path)


if __name__ == "__main__":
    main()
