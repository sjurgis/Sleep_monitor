#!/usr/bin/env python3
# make_synthetic.py - write a fake SLG1 file (wrist-like breathing + apneas + moves) to test analyze.py
import struct, sys, numpy as np
out = sys.argv[1] if len(sys.argv) > 1 else 'synthetic.slg'
fs, dur = 26, 40 * 60
t = np.arange(0, dur, 1 / fs); t0 = 1_766_000_000.0
rng = np.random.default_rng(1)
br = 0.25 + 0.02 * np.sin(2 * np.pi * t / 300)
phase = 2 * np.pi * np.cumsum(br) / fs
amp = np.full_like(t, 0.02)                      # ~2 mg wrist breathing motion
for s in (300, 600, 610 + 60, 900, 1500, 1560, 1620, 1680): amp[(t > s) & (t < s + 20)] = 0.001   # apneas
amp[(t > 450) & (t < 480)] *= 0.35               # hypopnea
acc = np.stack([0.3 + amp * np.sin(phase), 9.7 + 0.5 * amp * np.sin(phase), 1.2 + 0.2 * amp * np.cos(phase)], 1)
acc += rng.normal(0, 0.005, acc.shape)
gyr = rng.normal(0, 0.05, acc.shape) + np.stack([amp * 15 * np.cos(phase), amp * 8 * np.sin(phase), amp * 3 * np.cos(phase)], 1)
for s in (200, 1000, 2000):
    m = (t > s) & (t < s + 3); acc[m] += rng.normal(0, 2, (m.sum(), 3)); gyr[m] += rng.normal(0, 120, (m.sum(), 3))
with open(out, 'wb') as f:
    f.write(b'SLG1' + struct.pack('<Iq', 2, int(t0 * 1e6)) + bytes(48))
    for i in range(len(t)):
        us = int((t0 + t[i]) * 1e6)
        f.write(struct.pack('<BBHfffq', 1, 0, 0, *acc[i], us))
        f.write(struct.pack('<BBHfffq', 2, 0, 0, *gyr[i], us))
        if i % (60 * fs) == 0: f.write(struct.pack('<BBHfffq', 3, 0, 0, 100 - i // (600 * fs), -40, 3000, us))
print('wrote', out)
