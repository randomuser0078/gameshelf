#!/usr/bin/env python3
"""Game Shelf's interface sounds, made from scratch (no recordings, nothing downloaded): src/sounds/*.wav.
48 kHz mono 16-bit. The same script always writes the same files (fixed noise seed).
   tools/make-sounds.py            (writes into src/sounds next to this tools/ folder)"""
import math, os, random, struct, wave

RATE = 48000
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'sounds')


def silence(sec):
    return [0.0] * int(sec * RATE)


def add(buf, at, part, gain=1.0):
    start = int(at * RATE)
    if len(buf) < start + len(part):
        buf.extend([0.0] * (start + len(part) - len(buf)))
    for i, v in enumerate(part):
        buf[start + i] += v * gain


def tone(freq, sec, attack=0.004, tau=0.08, partials=((1, 1.0),)):
    """A struck tone: quick rise, exponential fall; partials = (frequency ratio, level)."""
    n = int(sec * RATE)
    out = []
    for i in range(n):
        t = i / RATE
        env = min(1.0, t / attack) * math.exp(-t / tau)
        out.append(env * sum(l * math.sin(2 * math.pi * freq * r * t) for r, l in partials))
    return out


def noise(sec, rng, lo, hi, env):
    """Noise through a simple band-pass (one-pole high-pass then low-pass), shaped by env(t, sec)."""
    n = int(sec * RATE)
    a_lo = math.exp(-2 * math.pi * lo / RATE)
    a_hi = math.exp(-2 * math.pi * hi / RATE)
    hp_prev_in = hp = lp = 0.0
    out = []
    for i in range(n):
        x = rng.uniform(-1, 1)
        hp = a_lo * (hp + x - hp_prev_in)
        hp_prev_in = x
        lp = (1 - a_hi) * hp + a_hi * lp
        out.append(lp * env(i / RATE, sec))
    return out


def fade_tail(buf, sec=0.01):
    n = min(len(buf), int(sec * RATE))
    for i in range(n):
        buf[len(buf) - n + i] *= 1 - i / n
    return buf


def write(name, buf, peak_db, top=None):
    """top: the level that becomes peak_db (default: this sound's own peak). Given, it keeps parts at a set loudness."""
    top = top or max(abs(v) for v in buf) or 1.0
    scale = 10 ** (peak_db / 20) / top
    path = os.path.join(OUT, name)
    with wave.open(path, 'wb') as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(b''.join(struct.pack('<h', int(round(max(-1, min(1, v * scale)) * 32767))) for v in buf))
    real = max(abs(v) for v in buf) * scale
    print('%-10s %5.0f ms  peak %5.1f dBFS' % (name, 1000 * len(buf) / RATE, 20 * math.log10(real)))


def main():
    os.makedirs(OUT, exist_ok=True)
    rng = random.Random(20261206)

    # hover: a light tap on the case's plastic: a short, soft tick with a little body (12-06: lowered 1650 -> 1100 Hz)
    def tap(freq):
        return tone(freq, 0.07, attack=0.0015, tau=0.014, partials=((1, 1.0), (1.79, 0.35), (2.71, 0.12)))
    tap_noise = noise(0.012, rng, 2500, 9000, lambda t, s: math.exp(-t / 0.002))   # shared: both taps alike but for pitch
    hover = silence(0.07)
    add(hover, 0, tap(1100))
    add(hover, 0, tap_noise, 0.25)
    write('hover.wav', fade_tail(hover), -16)

    # lift: the case is picked: the hover tap pitched up 3 semitones (12-06), and the case slides off the shelf
    # and comes forward: a soft swell of air. Each part keeps its own level (tap -16 dBFS, air -22 dBFS as before).
    def at_db(buf, db):
        top = max(abs(v) for v in buf) or 1.0
        return [v * 10 ** (db / 20) / top for v in buf]
    air = noise(0.5, rng, 250, 2200, lambda t, s: math.sin(math.pi * min(1, t / s)) ** 2 * (1 - 0.4 * t / s))
    picked = silence(0.07)
    add(picked, 0, tap(1100 * 2 ** (3 / 12)))
    add(picked, 0, tap_noise, 0.25)
    lift = at_db(fade_tail(air, 0.05), -22)
    add(lift, 0, at_db(fade_tail(picked), -16))
    write('lift.wav', lift, 0, top=1.0)

    # The click and the snap are as loud as in the first version (kept, 12-06): the level each file
    # is scaled from is fixed to that version's peak, so the notes that came and went never moved them.
    # open: the cover unlatches (a click) as it swings open (12-06: the chime, then the "dun", removed on request)
    opn = silence(0.12)
    add(opn, 0, noise(0.02, rng, 1200, 7000, lambda t, s: math.exp(-t / 0.003)), 0.6)
    add(opn, 0, tone(180, 0.08, attack=0.001, tau=0.02), 0.35)
    write('open.wav', fade_tail(opn, 0.02), -14, top=0.7784321450144074)

    # close (12-06): the tap a case makes when it is clicked (the hover tap 3 semitones up), then the hover tap right
    # after it, back to back, as the case starts to close: a little step down. Both at the hover's level. Was a snap.
    close = at_db(fade_tail(picked), -16)
    add(close, 0.075, at_db(fade_tail(hover), -16))
    write('close.wav', close, 0, top=1.0)

    # play (12-06): the closing taps in reverse, the hover tap then the pick tap, a step up as the game starts
    play = at_db(fade_tail(hover), -16)
    add(play, 0.075, at_db(fade_tail(picked), -16))
    write('play.wav', play, 0, top=1.0)

if __name__ == '__main__':
    main()
