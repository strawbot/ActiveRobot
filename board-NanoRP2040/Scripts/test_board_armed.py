#!/usr/bin/env python3
"""Prompted test of the wake name on the board (voice-arm at its default, 8 s).

usage: test_board_armed.py [trials=10]
Each trial: say the NAME then a command  -> the board must answer heard MARVIN, then heard <command>
            stay silent ~10 s            -> the board disarms
            say a bare command           -> the board must answer ignored <command> (STOP is accepted bare)
Reports name recall, commands accepted after the name, bare commands rejected, bare STOP accepted, and any
command accepted while it should have been disarmed. Run it after `voice-arm` is back at its default (a reboot does that).
"""
import os, re, sys, time, random, select, termios

PORT = "/dev/cu.usbmodemActiveRobotF101"
CMDS = ["go", "left", "right", "back", "sleep", "fast", "play", "off"]


def main():
    trials = int(sys.argv[1]) if len(sys.argv) > 1 else 10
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
        got, end = [], time.time() + sec
        while time.time() < end:
            if select.select([fd], [], [], 0.05)[0]: buf += os.read(fd, 1024)
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                t = line.decode(errors="replace")
                m = re.search(r'(heard|ignored|unsure) "(\w+)" score=(\d+)', t)
                if m: got.append((m.group(1), m.group(2).lower(), int(m.group(3))))
                elif "voice: armed" in t: got.append(("armed", "", 0))
                elif "voice: disarmed" in t: got.append(("disarmed", "", 0))
        return got

    def show(msg, colour="42;30"):
        print("\033[2J\033[H\n\n\033[1;%sm   %s   \033[0m\n" % (colour, msg), flush=True)

    show("SILENCE - do not speak yet (calibrating, ~12 s)", "44;37")
    pump(4.5)
    os.write(fd, b"5 dtmf-calibrate\r\n"); pump(7.0)
    os.write(fd, b"8 voice-arm\r\n"); pump(0.5)
    bare_stop = set(random.sample(range(trials), max(1, trials // 5)))
    name_ok = cmd_ok = bare_ok = stop_ok = stray = n_stop = 0
    log = []
    for t in range(trials):
        cmd = random.choice(CMDS)
        # The board is busy ~1.3 s after the name (its window + cooldown): the command comes after the arm blink.
        show("SAY:  MARVIN   (then wait for the blink)")
        ev = []
        t_end = time.time() + 4.0
        while time.time() < t_end:
            ev += pump(0.2)
            if any(e[0] == "armed" or e[:2] == ("heard", "marvin") for e in ev): break
        ev += pump(0.4)
        show("SAY:  %s" % cmd.upper())
        ev += pump(3.4)
        names = [i for i, e in enumerate(ev) if e[:2] == ("heard", "marvin")]
        n_ok = bool(names)
        c_ok = n_ok and any(e[:2] == ("heard", cmd) for e in ev[names[0] + 1:])
        name_ok += n_ok; cmd_ok += c_ok
        show("WAIT - say nothing (the board disarms)", "43;30")
        idle = pump(10.5)
        stray += sum(1 for e in idle if e[0] == "heard" and e[1] != "stop")
        bare = "stop" if t in bare_stop else random.choice(CMDS)
        show("SAY:  %s   (no name)" % bare.upper())
        ev2 = pump(3.4) + pump(1.2)
        if bare == "stop":
            n_stop += 1; ok = ("heard", "stop") in [e[:2] for e in ev2]; stop_ok += ok
        else:
            # What matters is that a bare command does NOTHING: it may be ignored as the right word or as a misheard one.
            ok = not any(e[0] == "heard" and e[1] != "stop" for e in ev2)
            bare_ok += ok
        log.append((cmd, n_ok, c_ok, bare, ok, ev, idle, ev2))
    os.close(fd)
    out = []
    def say(text=""): print(text); out.append(text)
    print("\033[2J\033[H")
    for i, (cmd, n_ok, c_ok, bare, ok, ev, idle, ev2) in enumerate(log, 1):
        f = lambda e: " ".join(f"{k}:{w}:{s}" if w else k for k, w, s in e) or "-"
        say(f"{i:2d}. name+{cmd:6s} name {'ok ' if n_ok else 'MISS'} cmd {'ok ' if c_ok else 'MISS'}  [{f(ev)}]   idle [{f(idle)}]   bare {bare:6s} {'ok' if ok else 'WRONG'} [{f(ev2)}]")
    nb = trials - n_stop
    say(f"\nname heard            {name_ok}/{trials}")
    say(f"command after name    {cmd_ok}/{trials}  (counting only trials where the name was heard: {cmd_ok}/{max(name_ok, 1)})")
    say(f"bare command did nothing {bare_ok}/{nb}   (ignored, or heard as another word and ignored)")
    if n_stop: say(f"bare STOP accepted    {stop_ok}/{n_stop}")
    say(f"commands accepted while it should be disarmed (idle): {stray}")
    os.makedirs(os.path.join(os.path.dirname(os.path.abspath(__file__)), "live_out"), exist_ok=True)
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "live_out", time.strftime("armed_test_%Y%m%d_%H%M%S.txt"))
    open(path, "w").write("\n".join(out) + "\n"); print("saved", path)


if __name__ == "__main__":
    main()
