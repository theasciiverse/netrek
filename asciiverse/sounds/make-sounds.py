#!/usr/bin/env python3
"""Synthesises the sounds of Netrek for Asciiverse, the 19 files COW's
sound.c loads (nt_*.wav), from nothing but arithmetic: oscillators,
noise, filters and envelopes.  Seeded, so every run writes the same files.

    python3 asciiverse/sounds/make-sounds.py [DIR]   (default: beside this file)
"""
import math, os, random, struct, sys, wave

RATE = 22050
rnd = random.Random(1988)


def secs(t):
    return int(t * RATE)


def env(n, attack, release, curve=1.0):
    """Attack in seconds, then a decay to silence over the rest."""
    a = max(1, secs(attack))
    out = []
    for i in range(n):
        if i < a:
            out.append(i / a)
        else:
            x = (i - a) / max(1, n - a)
            out.append((1 - x) ** curve)
    return out


def sweep(f0, f1, t, shape='sine', curve=1.0):
    n = secs(t)
    out, ph = [], 0.0
    for i in range(n):
        x = (i / n) ** curve
        f = f0 + (f1 - f0) * x
        ph += 2 * math.pi * f / RATE
        if shape == 'sine':
            v = math.sin(ph)
        elif shape == 'square':
            v = 1.0 if math.sin(ph) >= 0 else -1.0
        elif shape == 'saw':
            v = ((ph / (2 * math.pi)) % 1.0) * 2 - 1
        else:
            v = 2 / math.pi * math.asin(math.sin(ph))
        out.append(v)
    return out


def noise(t):
    return [rnd.uniform(-1, 1) for _ in range(secs(t))]


def lowpass(x, cutoff0, cutoff1=None):
    """One pole low pass, its cutoff gliding from cutoff0 to cutoff1."""
    if cutoff1 is None:
        cutoff1 = cutoff0
    out, y, n = [], 0.0, len(x)
    for i, v in enumerate(x):
        c = cutoff0 + (cutoff1 - cutoff0) * i / max(1, n)
        a = 1 - math.exp(-2 * math.pi * c / RATE)
        y += a * (v - y)
        out.append(y)
    return out


def mul(x, e):
    return [a * b for a, b in zip(x, e)]


def mix(*parts):
    n = max(len(p) for p, _ in parts)
    out = [0.0] * n
    for p, g in parts:
        for i, v in enumerate(p):
            out[i] += v * g
    return out


def seq(*parts):
    out = []
    for p in parts:
        out += p
    return out


def silence(t):
    return [0.0] * secs(t)


def norm(x, peak):
    m = max(1e-9, max(abs(v) for v in x))
    return [v * peak / m for v in x]


def write(dirname, name, x, peak=0.7):
    x = norm(x, peak)
    with wave.open(os.path.join(dirname, name), 'wb') as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(b''.join(struct.pack('<h', int(max(-1, min(1, v)) * 32767)) for v in x))


def torp(f0, f1, t):
    tone = sweep(f0, f1, t, 'tri', 0.6)
    hiss = lowpass(noise(t), 4000, 800)
    return mul(mix((tone, 1.0), (hiss, 0.25)), env(len(tone), 0.004, 0, 2.2))


def phaser(base, t):
    n = secs(t)
    out, ph, ph2 = [], 0.0, 0.0
    for i in range(n):
        f = base * (1 + 0.04 * math.sin(2 * math.pi * 31 * i / RATE))
        ph += 2 * math.pi * f / RATE
        ph2 += 2 * math.pi * f * 2.01 / RATE
        v = (((ph / (2 * math.pi)) % 1.0) * 2 - 1) * 0.6 + math.sin(ph2 + 2 * math.sin(ph)) * 0.4
        out.append(v)
    out = lowpass(out, 5000, 1500)
    return mul(out, env(n, 0.01, 0, 1.4))


def boom(t, cutoff0, cutoff1, rumble):
    n = secs(t)
    body = lowpass(noise(t), cutoff0, cutoff1)
    low = sweep(rumble * 1.6, rumble * 0.6, t, 'sine', 0.5)
    crack = mul(noise(0.05), env(secs(0.05), 0.001, 0, 3))
    return mix((mul(body, env(n, 0.005, 0, 2.0)), 1.0),
               (mul(low, env(n, 0.01, 0, 1.5)), 0.6),
               (crack, 0.5))


def chime(freqs, t, gap):
    parts = []
    for k, f in enumerate(freqs):
        tone = mix((sweep(f, f, t, 'sine'), 1.0), (sweep(2 * f, 2 * f, t, 'sine'), 0.25))
        parts.append((silence(gap * k) + mul(tone, env(len(tone), 0.005, 0, 2.5)), 1.0))
    return mix(*parts)


def shimmer(up, t):
    n = secs(t)
    out = []
    for k in range(5):
        f0 = 300 * (1.5 ** k)
        a, b = (f0, f0 * 2) if up else (f0 * 2, f0)
        tone = sweep(a, b, t, 'sine')
        out.append((tone, 0.3 / (k + 1)))
    air = lowpass(noise(t), 3000)
    e = [((i / n) if up else (1 - i / n)) ** 1.5 for i in range(n)]
    return mul(mix(*(out + [(air, 0.15)])), e)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    d = sys.argv[1] if len(sys.argv) > 1 else here
    os.makedirs(d, exist_ok=True)

    write(d, 'nt_fire_torp.wav', torp(1500, 260, 0.20), 0.6)
    write(d, 'nt_fire_torp_other.wav', torp(1100, 220, 0.16), 0.3)
    write(d, 'nt_phaser.wav', phaser(180, 0.40), 0.55)
    write(d, 'nt_phaser_other.wav', phaser(150, 0.30), 0.28)
    write(d, 'nt_fire_plasma.wav',
          mul(mix((sweep(90, 420, 0.6, 'saw', 0.7), 0.6),
                  (lowpass(noise(0.6), 2500, 400), 0.5)), env(secs(0.6), 0.03, 0, 1.6)), 0.6)
    write(d, 'nt_plasma_hit.wav', boom(0.7, 1800, 150, 55), 0.7)
    write(d, 'nt_torp_hit.wav', boom(0.28, 3500, 500, 90), 0.55)
    write(d, 'nt_explosion.wav', boom(1.6, 2500, 80, 45), 0.8)
    write(d, 'nt_explosion_other.wav', boom(1.1, 2000, 120, 55), 0.45)
    write(d, 'nt_sbexplosion.wav',
          seq(boom(0.9, 3000, 300, 40), boom(2.2, 2200, 60, 32)), 0.85)
    write(d, 'nt_shield_up.wav',
          mul(sweep(320, 960, 0.22, 'tri', 0.7), env(secs(0.22), 0.02, 0, 1.2)), 0.4)
    write(d, 'nt_shield_down.wav',
          mul(sweep(900, 300, 0.22, 'tri', 0.7), env(secs(0.22), 0.01, 0, 1.2)), 0.4)
    write(d, 'nt_cloaked.wav', shimmer(False, 0.7), 0.45)
    write(d, 'nt_uncloak.wav', shimmer(True, 0.7), 0.45)
    write(d, 'nt_message.wav', chime([880, 1320], 0.12, 0.07), 0.35)
    klaxon = []
    for _ in range(3):
        k = sweep(420, 760, 0.32, 'square', 0.8)
        klaxon += mul(lowpass(k, 3000), env(len(k), 0.01, 0, 0.3)) + silence(0.06)
    write(d, 'nt_warning.wav', klaxon, 0.45)
    beeps = []
    for k in range(5):
        f = 990 - 110 * k
        b = sweep(f, f, 0.12, 'square')
        beeps += mul(lowpass(b, 2500), env(len(b), 0.005, 0, 0.5)) + silence(0.38)
    write(d, 'nt_self_destruct.wav', beeps, 0.4)
    whoosh = mul(lowpass(noise(0.7), 300, 4000), env(secs(0.7), 0.4, 0, 2))
    write(d, 'nt_enter_ship.wav',
          mix((whoosh, 0.5), (silence(0.35) + chime([523, 659, 784], 0.5, 0.09), 0.8)), 0.55)
    # The intro: a rising fourths figure over a slow swell.
    notes = [(220, 0.0), (293.7, 0.25), (392, 0.5), (523.3, 0.75), (587.3, 1.0)]
    parts = [(silence(st) + chime([f], 1.6, 0), 0.7) for f, st in notes]
    pad = mix((sweep(110, 110, 2.8, 'saw'), 0.3), (sweep(165, 165, 2.8, 'saw'), 0.2))
    pad = mul(lowpass(pad, 300, 1400), [math.sin(math.pi * i / secs(2.8)) for i in range(secs(2.8))])
    write(d, 'nt_intro.wav', mix(*(parts + [(pad, 0.6)])), 0.55)


if __name__ == '__main__':
    main()
