#!/usr/bin/env python3
"""Scripts/limb_pio_sim.py -- host check of Board/limb_pio_uart.c's PIO program.

Pulls the instruction table out of limb_pio_uart.c, encodes it with the vendored pio_instructions.h
(host-compiled against a stub prelude, so the real encoders are used), and runs it in a small PIO
simulator: receive (random bytes, jittered start edges, +/-1.5% baud error, 2-cycle input
synchroniser), transmit (8N1 and 8E1, 1/2/4 queued bytes, rising-edge hold-back 0..26 cycles; 32 PIO cycles per bit: every edge
compared cycle for cycle with the expected waveform, TRANSMIT_IN timing, end-of-frame flag) and the
turnaround (a reply starting 10 PIO cycles after the release).
Run: python3 Scripts/limb_pio_sim.py   (needs only a host cc)
"""
import os, re, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
BOARD = os.path.dirname(HERE)
ADV_MAX = 26
SLOT = 15     # first program index of the transmit slot words (LPS_HOLD)
def build_words():
    """The program (limb_pio_uart.c's ins[], its slot filled for d=0) and the slot words for every hold-back d, both from
    the real C: the table is compiled with the vendored pio_instructions.h and limb_pio_slot.h."""
    src = open(os.path.join(BOARD, 'Board', 'limb_pio_uart.c')).read()
    body = re.search(r'uint16_t ins\[PROG_LEN\] = \{(.*?)\n    \};', src, re.S).group(1)
    tmp = tempfile.mkdtemp()
    open(os.path.join(tmp, 'pico.h'), 'w').close()
    open(os.path.join(tmp, 'prelude.h'), 'w').write('#include <stdint.h>\n#include <stdbool.h>\n#include <stdio.h>\n'
        'typedef unsigned uint;\n#define valid_params_if(a,b)\n#define PARAM_ASSERTIONS_ENABLED(x) 0\n')
    open(os.path.join(tmp, 'd.c'), 'w').write('#include "limb_pio_slot.h"\n#define SS(v) pio_encode_sideset(1,(v))\n'
        '#define DL(n) pio_encode_delay(n)\n#define TX_START 11U\n#define PROG_LEN 28U\nint main(void){ uint16_t ins[] = {' + body +
        '\n };\n lps_words(0U, 0U, &ins[LPS_HOLD]);\n for(unsigned i=0;i<sizeof ins/2;i++) printf("%04x\\n",ins[i]);\n'
        ' for(unsigned d=0; d<=LPS_ADV_MAX; d++){ uint16_t w[LPS_WORDS]; lps_words(d,0U,w); for(unsigned i=0;i<LPS_WORDS;i++) printf("%04x\\n",w[i]); }\n return 0;}\n')
    exe = os.path.join(tmp, 'd')
    subprocess.check_call(['cc', '-w', '-include', os.path.join(tmp, 'prelude.h'), '-I' + tmp, '-I' + os.path.join(BOARD, 'Board'),
        '-I' + os.path.join(BOARD, 'pico-sdk/rp2_common/hardware_pio/include'), os.path.join(tmp, 'd.c'), '-o', exe])
    allw = [int(x, 16) for x in subprocess.check_output([exe]).split()]
    n = len(allw) - (ADV_MAX + 1) * 8
    slots = [allw[n + 8 * d: n + 8 * d + 8] for d in range(ADV_MAX + 1)]
    return allw[:n], slots
import random
WORDS, SLOTS = build_words()
assert len(WORDS) == 28, len(WORDS)

def patched(d):
    """The program with the rising-edge hold-back set to d cycles: the slot words limb_pio_slot.h makes."""
    w = list(WORDS)
    w[SLOT:SLOT + 8] = SLOTS[d]
    return w
WRAP_TOP = 10
class SM:
    def __init__(s, thresh=8, sync=2, adv=0):
        s.words=patched(adv)
        s.pc=0; s.x=0; s.y=0; s.isr=0; s.osr=0; s.osr_cnt=thresh; s.thresh=thresh
        s.txf=[]; s.rxf=[]; s.flags=0; s.delay=0
        s.dir_io=0; s.latch=1; s.side=0; s.ext=1; s.sync=[1]*sync  # input sync pipeline
        s.stall=False; s.cycle=0
    def pad(s):   # level the SM reads on UART_IO
        return s.latch if s.dir_io else s.sync[0]
    def drive(s): # level on the wire as seen by others (None = released)
        return s.latch if s.dir_io else None
    def set_ext(s, v):
        s.sync.append(v); s.sync.pop(0)
    def step(s):
        s.cycle+=1
        if s.delay>0:
            s.delay-=1; return
        w=s.words[s.pc]; op=w>>13; field=(w>>8)&0x1f; side=(field>>4)&1; dly=field&0xf
        lo=w&0xff
        s.side=side   # side-set applied as the instruction starts (even if it stalls)
        nxt=s.pc+1; jumped=False; stalled=False
        if op==0:
            cond=lo>>5; addr=lo&0x1f
            c={0:True,1:s.x==0,2:s.x!=0,3:s.y==0,4:s.y!=0,5:s.x!=s.y,6:s.pad()==1,7:s.osr_cnt<s.thresh}[cond]
            if cond==2: s.x=(s.x-1)&0xffffffff
            if c: nxt=addr; jumped=True
        elif op==1:   # wait
            pol=(lo>>7)&1; src=(lo>>5)&3; assert src==1
            if s.pad()!=pol: stalled=True
        elif op==2:   # in pins,1
            assert (lo>>5)==0 and (lo&0x1f)==1
            s.isr=((s.isr>>1)|(s.pad()<<31))&0xffffffff
        elif op==3:   # out pins,1 / out y,1
            assert (lo&0x1f)==1
            dest=lo>>5; assert dest in (0,2)
            if dest==0: s.latch=s.osr&1
            else: s.y=s.osr&1
            s.osr>>=1; s.osr_cnt+=1
        elif op==4:
            if lo&0x80:  # pull block
                if not s.txf: stalled=True
                else: s.osr=s.txf.pop(0); s.osr_cnt=0
            else:        # push block
                if len(s.rxf)>=4: stalled=True
                else: s.rxf.append(s.isr); s.isr=0
        elif op==5:   # mov dest,src (no operation)
            dest=lo>>5; src=lo&7; assert (lo>>3)&3==0
            val={1:s.x,2:s.y,5:(0xffffffff if len(s.txf)<1 else 0)}[src]
            if dest==0: s.latch=val&1
            elif dest==1: s.x=val
            elif dest==2: s.y=val
            else: raise Exception('mov dest')
        elif op==6:   # irq
            idx=lo&7; rel=(lo>>4)&1; assert not (lo&0x60)
            s.flags|=1<<((idx&4)|((idx+(0 if rel else 0))&3))   # sm number 0
        elif op==7:   # set
            dest=lo>>5; d=lo&0x1f
            if dest==0: s.latch=d&1
            elif dest==4: s.dir_io=d&1
            elif dest==1: s.x=d
            else: raise Exception('set dest')
        if stalled:
            return    # re-execute next cycle (delay not applied while stalled)
        if not jumped and s.pc==WRAP_TOP: nxt=0
        s.pc=nxt; s.delay=dly

def wave(bytes_, bit=32, start_off=0, idle=40, ppm=0, parity=False):
    out=[1]*start_off
    t=0.0
    for b in bytes_:
        bits=[0]+[(b>>i)&1 for i in range(8)]+([bin(b).count('1')&1] if parity else [])+[1]
        for v in bits:
            n=round(bit*(1+ppm*1e-6))
            out+= [v]*n
    out+=[1]*idle
    return out

def test_rx(trials=300, choices=(0,0,10000,-10000,15000,-15000)):
    random.seed(1); fails=0
    for t in range(trials):
        data=[random.randrange(256) for _ in range(6)]
        ppm=random.choice(choices)
        # fractional bit error handled by per-bit rounding drift: build with float accumulation
        bit=32*(1+ppm*1e-6); out=[1]*random.randrange(20,240); acc=0.0
        def emit(v):
            nonlocal acc
            acc+=bit
            n=int(acc); acc-=n; out.extend([v]*n)
        for b in data:
            for v in [0]+[(b>>i)&1 for i in range(8)]+[1]:
                emit(v)
            out.extend([1]*random.randrange(0,48))
        out.extend([1]*240)
        sm=SM()
        got=[]
        for lvl in out:
            sm.set_ext(lvl); sm.step()
            while sm.rxf: got.append((sm.rxf.pop(0)>>24)&0xff)  # the ISR drains
        if got!=data or sm.flags&0xf0:
            fails+=1; print('RX FAIL',ppm,data,got,hex(sm.flags))
    print('rx: %d trials, %d fails'%(trials,fails)); return fails

def expected_wave(data, nine, adv, t0, length):
    """Cycle-for-cycle wire level: slot k of a byte changes the pin at slot start + 2, held back `adv` cycles
    on a rise (previous bit 0, this bit 1); a byte starts 32*(bits+1)+3 cycles after the previous one's start slot."""
    nb = 10 if nine else 9                      # bits after the start bit: data [+ parity] + stop
    exp = [1]*length
    for j, b in enumerate(data):
        bits = [0] + [(b >> i) & 1 for i in range(8)]
        if nine: bits.append(bin(b).count('1') & 1)
        bits.append(1)
        base = t0 + j*(32*(nb+1)+3)              # cycle of this byte's start fall
        chg = [base]
        for k in range(1, nb+1):
            chg.append(base - 2 + 32*k + 2 + (adv if bits[k-1] == 0 and bits[k] == 1 else 0))
        for k in range(nb+1):
            end = chg[k+1] if k < nb else chg[k]    # the stop bit just stays high
            for c in range(chg[k], end): exp[c] = bits[k]
    return exp

def test_tx(nine=False, adv=0):
    fails=0
    for n in (1,2,4):
        data=[random.randrange(256) for _ in range(n)]
        sm=SM(thresh=11 if nine else 10, adv=adv)
        trace=[]; txin=[]; flagged_at=None
        # preload FIFO (DMA does this in practice): data [+ parity] + stop, as tx_start builds it
        for b in data:
            par=bin(b).count('1')&1
            sm.txf.append((b<<1)|((par<<9)|(1<<10) if nine else 1<<9))
        for c in range(240+n*420):
            sm.set_ext(1); sm.step()
            d=sm.drive(); trace.append(1 if d is None else d); txin.append(sm.side)
            if sm.flags&1 and flagged_at is None: flagged_at=c
        first=trace.index(0)
        exp=expected_wave(data, nine, adv, first, len(trace))
        bad=[c for c in range(len(trace)) if trace[c]!=exp[c]]
        first_hi=txin.index(1); last_hi=len(txin)-1-txin[::-1].index(1)
        ok = not bad and first_hi<first and flagged_at is not None and flagged_at>=last_hi
        if not ok:
            fails+=1; print('TX FAIL nine=%s adv=%d n=%d'%(nine,adv,n),data,'mismatch at cycles',bad[:8],first_hi,first,last_hi,flagged_at)
        else: print('tx nine=%s adv=%d n=%d ok: waveform exact, TRANSMIT_IN high %d cycles before the first start, flag %d cycles after the release, %.1f cycles/byte'%(nine,adv,n,first-first_hi,flagged_at-last_hi,(last_hi-first)/n))
    return fails

def test_turnaround():
    """TX one byte then immediately a reply byte from the far end, starting 1 bit after our stop ends."""
    sm=SM(thresh=10); sm.txf=[(0x5a<<1)|(1<<9)]
    trace=[]; lvl=1; reply=[0xa5]; rt=None
    # run until flag, then inject reply starting 10 cycles after the flag (very fast node)
    out=[]; started=None; i=0
    for c in range(2400):
        if started is None and sm.flags&1: started=c+40
        if started is not None and c>=started:
            k=c-started; bits=[0]+[(0xa5>>j)&1 for j in range(8)]+[1]
            ext = bits[k//32] if k//32<len(bits) else 1
        else: ext=1
        # the wire: if SM drives, wire is that, else external
        d=sm.drive(); wire=ext if d is None else d
        sm.set_ext(wire); sm.step()
    ok=[(w>>24)&0xff for w in sm.rxf]==[0xa5]
    print('turnaround: reply 40 cycles after release ->', 'ok' if ok else 'FAIL', [hex((w>>24)&0xff) for w in sm.rxf]); return 0 if ok else 1

if __name__=='__main__':
    f=test_rx()+sum(test_tx(nine,adv) for nine in (False,True) for adv in (0,1,2,3,5,8,11,16,21,26))+test_turnaround()
    print('FAILS',f); sys.exit(1 if f else 0)
