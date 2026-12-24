#!/usr/bin/env python3
"""Generate the game's WAV sound effects procedurally (no audio assets needed).

Mirrors the runtime synthesiser in src/core/audio_synth.cpp so the files in
assets/sfx/ match what the game generates in-memory when a file is missing.

    python3 tools/gen_sounds.py            # writes assets/sfx/*.wav
    python3 tools/gen_sounds.py --out DIR  # custom output directory

Layers of the gunshot (shoot.wav):
  * 4 ms high-frequency noise "crack" (crude high-passed white noise)
  * low-passed noise body with ~0.22 s exponential decay
  * pitch-dropping sine thump (150 Hz -> 38 Hz)
  * short mechanism click at 14 ms
Everything is soft-clipped, normalised to 0.92 peak and fade-tailed.
"""
import argparse
import math
import os
import random
import struct
import wave

SR = 44100


def soft_clip(x):
    return math.tanh(x * 1.15)


def normalize(samples, target):
    peak = max(0.0, max(abs(s) for s in samples)) if samples else 0.0
    if peak < 1e-6:
        return samples
    scale = target / peak
    samples = [soft_clip(s * scale * 1.4) for s in samples]
    peak = max(0.0, max(abs(s) for s in samples))
    if peak < 1e-6:
        return samples
    scale = target / peak
    return [s * scale for s in samples]


def fade_out(samples, seconds):
    n = min(int(seconds * SR), len(samples))
    for i in range(n):
        idx = len(samples) - n + i
        g = i / max(1, n)
        samples[idx] *= (1.0 - g) ** 1.5
    return samples


def silence(seconds):
    return [0.0] * int(seconds * SR)


def gen_shot():
    rng = random.Random(0xC0FFEE)
    out = silence(0.35)
    lp = 0.0
    phase = 0.0
    prev_white = 0.0
    for i in range(len(out)):
        t = i / SR
        w = rng.uniform(-1.0, 1.0)
        lp += 0.22 * (w - lp)
        hp = w - prev_white * 0.96
        prev_white = w
        crack_env = (1.0 - t / 0.004) if t < 0.004 else 0.0
        crack = hp * crack_env * crack_env * 1.5
        body = lp * math.exp(-t * 17.0) * 1.5
        freq = 38.0 + 112.0 * math.exp(-t * 26.0)
        phase += freq * 2.0 * math.pi / SR
        thump = math.sin(phase) * math.exp(-t * 13.0) * 0.85
        mech = 0.0
        if 0.014 < t < 0.017:
            mech = w * 0.35 * (1.0 - (t - 0.014) / 0.003)
        out[i] = crack + body + thump + mech
    return fade_out(normalize(out, 0.92), 0.04)


def gen_m4(variant):
    v = variant % 3
    rng = random.Random(0x4D4152 + v * 0x9E37)
    out = silence(0.26)
    rear_t = 0.030 + 0.004 * v
    spring_t = 0.053 + 0.003 * ((v + 1) % 3)
    chamber_t = 0.084 + 0.004 * ((v + 2) % 3)
    eject_t = 0.100 + 0.003 * v
    rear_amp = 0.42 + 0.08 * v
    chamber_amp = 0.55 + 0.07 * ((v + 1) % 3)
    lp = 0.0
    prev_white = 0.0
    phase = 0.0

    def burst(t, w, start, dur, amp, tone, decay):
        dt = t - start
        if dt < 0.0 or dt > dur:
            return 0.0
        return (w * 0.75 + math.sin(dt * 2.0 * math.pi * tone) * 0.55) * amp * math.exp(-dt * decay)

    for i in range(len(out)):
        t = i / SR
        w = rng.uniform(-1.0, 1.0)
        lp += 0.24 * (w - lp)
        hp = w - prev_white * 0.96
        prev_white = w
        crack_env = (1.0 - t / 0.0035) if t < 0.0035 else 0.0
        crack = hp * crack_env * crack_env * 1.6
        body = lp * math.exp(-t * 15.0) * 1.45
        freq = 42.0 + 105.0 * math.exp(-t * 30.0)
        phase += freq * 2.0 * math.pi / SR
        thump = math.sin(phase) * math.exp(-t * 16.0) * 0.8
        action = (
            burst(t, w, rear_t, 0.020, rear_amp, 1750.0, 150.0) * (1.0 + 0.05 * v)
            + burst(t, w, chamber_t, 0.022, chamber_amp, 950.0, 120.0)
            + burst(t, w, eject_t, 0.025, 0.26, 4100.0, 220.0)
        )
        sdt = t - spring_t
        if 0.0 <= sdt < 0.035:
            ph = sdt / 0.035
            sfreq = 3000.0 - 900.0 * ph
            action += (math.sin(sdt * 2.0 * math.pi * sfreq) * 0.055 + w * 0.025) * math.sin(math.pi * ph)
        out[i] = crack + body + thump + action
    return fade_out(normalize(out, 0.95), 0.05)


def gen_step(left):
    rng = random.Random(0x57E1 if left else 0xF007)
    out = silence(0.17)
    lp_alpha = 0.16 if left else 0.13
    thump_start = 118.0 if left else 104.0
    lp = 0.0
    mid = 0.0
    phase = 0.0
    for i in range(len(out)):
        t = i / SR
        w = rng.uniform(-1.0, 1.0)
        lp += lp_alpha * (w - lp)
        mid += 0.55 * (w - mid)
        freq = 48.0 + thump_start * math.exp(-t * 26.0)
        phase += freq * 2.0 * math.pi / SR
        heel_env = math.exp(-t * 34.0)
        thump = math.sin(phase) * heel_env * 0.85
        scrape_env = (t / 0.015) if t < 0.015 else math.exp(-(t - 0.015) * 20.0)
        scrape = (mid - lp) * scrape_env * 0.35 if t < 0.13 else 0.0
        toe = w * 0.25 * (1.0 - (t - 0.105) / 0.013) if 0.105 < t < 0.118 else 0.0
        out[i] = thump + scrape + toe + lp * heel_env * 0.25
    return fade_out(normalize(out, 0.78), 0.03)


def gen_hit():
    out = silence(0.07)
    for i in range(len(out)):
        t = i / SR
        env = math.exp(-t * 55.0)
        out[i] = math.sin(t * 2.0 * math.pi * 1900.0) * env * 0.7
    return fade_out(normalize(out, 0.8), 0.015)


def gen_kill():
    out = silence(0.22)
    for i in range(len(out)):
        t = i / SR
        freq = 1150.0 if t < 0.09 else 1750.0
        lt = t if t < 0.09 else t - 0.09
        env = math.exp(-lt * 22.0)
        v = math.sin(t * 2.0 * math.pi * freq) * env
        v += 0.35 * math.sin(t * 2.0 * math.pi * freq * 2.0) * env
        out[i] = v * 0.6
    return fade_out(normalize(out, 0.85), 0.05)


def gen_reload():
    rng = random.Random(0xBEEF)
    out = silence(1.05)
    clicks = [(0.02, 900.0), (0.42, 650.0), (0.78, 1250.0)]
    lp = 0.0
    for i in range(len(out)):
        t = i / SR
        w = rng.uniform(-1.0, 1.0)
        lp += 0.3 * (w - lp)
        v = lp * 0.12
        for ct, pitch in clicks:
            dt = t - ct
            if 0.0 <= dt < 0.045:
                env = math.exp(-dt * 90.0)
                v += (w * 0.8 + math.sin(dt * 2.0 * math.pi * pitch) * 0.6) * env
        out[i] = v
    return fade_out(normalize(out, 0.8), 0.05)


def gen_empty():
    rng = random.Random(0xD00D)
    out = silence(0.05)
    for i in range(len(out)):
        t = i / SR
        env = math.exp(-t * 140.0)
        out[i] = (rng.uniform(-1.0, 1.0) * 0.8 +
                  math.sin(t * 2.0 * math.pi * 2400.0) * 0.4) * env
    return fade_out(normalize(out, 0.7), 0.01)


def gen_spawn():
    out = silence(0.16)
    for i in range(len(out)):
        t = i / SR
        freq = 520.0 + 700.0 * (t / 0.16)
        env = math.sin(math.pi * min(1.0, t / 0.16))
        out[i] = math.sin(t * 2.0 * math.pi * freq) * env * 0.5
    return fade_out(normalize(out, 0.7), 0.02)


def gen_pistol():
    rng = random.Random(0x5157)
    out = silence(0.18)
    phase = 0.0
    prev_white = 0.0
    for i in range(len(out)):
        t = i / SR
        w = rng.uniform(-1.0, 1.0)
        hp = w - prev_white * 0.96
        prev_white = w
        crack_env = (1.0 - t / 0.003) if t < 0.003 else 0.0
        crack = hp * crack_env * crack_env * 1.6
        freq = 60.0 + 130.0 * math.exp(-t * 40.0)
        phase += freq * 2.0 * math.pi / SR
        thump = math.sin(phase) * math.exp(-t * 30.0) * 0.7
        out[i] = crack + thump + w * math.exp(-t * 60.0) * 0.4
    return fade_out(normalize(out, 0.9), 0.02)


def gen_katana():
    rng = random.Random(0x1357)
    out = silence(0.24)
    lp = 0.0
    phase = 0.0
    for i in range(len(out)):
        t = i / SR
        ph = t / 0.24
        w = rng.uniform(-1.0, 1.0)
        alpha = 0.04 + 0.5 * ph
        lp += alpha * (w - lp)
        freq = 2400.0 + 1800.0 * ph
        phase += freq * 2.0 * math.pi / SR
        ring = math.sin(phase) * 0.12
        env = math.sin(math.pi * min(1.0, ph))
        out[i] = (lp * 1.7 + ring) * env
    return fade_out(normalize(out, 0.8), 0.03)


def gen_rocket():
    rng = random.Random(0x2468)
    out = silence(0.5)
    lp = 0.0
    phase = 0.0
    for i in range(len(out)):
        t = i / SR
        w = rng.uniform(-1.0, 1.0)
        lp += 0.28 * (w - lp)
        phase += 65.0 * 2.0 * math.pi / SR
        thump = math.sin(phase) * math.exp(-t * 16.0) * 0.7
        out[i] = lp * 1.4 * math.exp(-t * 5.0) + thump
    return fade_out(normalize(out, 0.9), 0.08)


def gen_explosion():
    rng = random.Random(0x9753)
    out = silence(0.9)
    lp = 0.0
    phase = 0.0
    for i in range(len(out)):
        t = i / SR
        w = rng.uniform(-1.0, 1.0)
        lp += 0.13 * (w - lp)
        freq = 30.0 + 55.0 * math.exp(-t * 4.0)
        phase += freq * 2.0 * math.pi / SR
        boom = math.sin(phase) * 0.85
        out[i] = (lp * 1.9 + boom) * math.exp(-t * 4.2)
    return fade_out(normalize(out, 0.95), 0.12)


def gen_pickup():
    out = silence(0.18)
    phase = 0.0
    for i in range(len(out)):
        t = i / SR
        freq = 880.0 if t < 0.08 else 1320.0
        local_t = t if t < 0.08 else (t - 0.08)
        phase += freq * 2.0 * math.pi / SR
        out[i] = math.sin(phase) * math.exp(-local_t * 18.0) * 0.6
    return fade_out(normalize(out, 0.8), 0.04)


def write_wav(path, samples):
    frames = b"".join(
        struct.pack("<h", max(-32767, min(32767, int(max(-1.0, min(1.0, s)) * 32767))))
        for s in samples
    )
    with wave.open(path, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(SR)
        wf.writeframes(frames)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "assets", "sfx"),
                    help="output directory (default: assets/sfx next to the repo root)")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    sounds = {
        "shoot.wav": gen_shot(),
        "m4_1.wav": gen_m4(0),
        "m4_2.wav": gen_m4(1),
        "m4_3.wav": gen_m4(2),
        "step_left.wav": gen_step(True),
        "step_right.wav": gen_step(False),
        "hit.wav": gen_hit(),
        "kill.wav": gen_kill(),
        "reload.wav": gen_reload(),
        "empty.wav": gen_empty(),
        "spawn.wav": gen_spawn(),
        "pistol.wav": gen_pistol(),
        "katana.wav": gen_katana(),
        "rocket.wav": gen_rocket(),
        "explosion.wav": gen_explosion(),
        "pickup.wav": gen_pickup(),
    }
    for name, samples in sounds.items():
        path = os.path.join(args.out, name)
        write_wav(path, samples)
        peak = max(abs(s) for s in samples)
        print(f"wrote {path}: {len(samples)/SR:.2f}s peak={peak:.2f}")


if __name__ == "__main__":
    main()
