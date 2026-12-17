#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""analyze.py - offline breathing / sleep-apnea screening analysis of sleeplogd (.slg) sessions.

Primary method: Hayano et al., Sci Rep 2024 (PMC10876631) wrist-IMU respiratory event index (REI):
  each axis band-passed 0.13-0.70 Hz -> R = sqrt(X^2+Y^2+Z^2) -> band-pass again -> rectify ->
  upper envelope -> fast trend (3 s moving average) vs slow trend (30 s moving average) ->
  an event is a fast-trend drop lasting 10-90 s whose area between the trends exceeds 35 % of the
  area under the slow trend. Done separately for accelerometer and gyroscope. REI = events / hour.
Also: breathing rate per still 60 s epoch (spectral), minute activity / sleep-wake (actigraphy-style),
wrist orientation, and a port of midibody/Sleep_monitor's breath detector (secondary).
NOT a medical device; output is for personal experimentation only.
"""
import argparse, struct, sys, json
import numpy as np
from scipy.signal import butter, sosfiltfilt, welch, find_peaks
from scipy.ndimage import binary_dilation, uniform_filter1d

G = 9.80665
FS = 10.0                       # processing rate (Hz); breathing band is < 0.7 Hz
REC = np.dtype([('type', 'u1'), ('flags', 'u1'), ('pad', '<u2'), ('x', '<f4'), ('y', '<f4'), ('z', '<f4'), ('t', '<i8')])

def load_slg(path, include_preroll=False):
    raw = open(path, 'rb').read()
    if raw[:4] != b'SLG1':
        sys.exit('not a SLG1 file')
    ver = struct.unpack_from('<I', raw, 4)[0]
    if ver != 2:
        sys.exit('unsupported SLG version %d' % ver)
    rec = np.frombuffer(raw[64:64 + (len(raw) - 64) // 24 * 24], dtype=REC)
    out = {'start_us': struct.unpack_from('<q', raw, 8)[0]}
    keep = np.ones(len(rec), bool) if include_preroll else (rec['flags'] & 1) == 0
    for name, typ in (('acc', 1), ('gyr', 2)):
        r = rec[(rec['type'] == typ) & keep]
        o = np.argsort(r['t'], kind='stable'); r = r[o]
        out[name] = (r['t'] / 1e6, np.stack([r['x'], r['y'], r['z']], 1).astype(float))
    b = rec[rec['type'] == 3]
    out['batt'] = (b['t'] / 1e6, b['x'].astype(float), b['y'].astype(float))
    m = rec[rec['type'] == 4]
    out['markers'] = [(float(t) / 1e6, float(x), float(y)) for t, x, y in zip(m['t'], m['x'], m['y'])]
    out['n_preroll'] = int(((rec['flags'] & 1) == 1).sum())
    return out

def resample(t, v, t0, t1, fs=FS):
    tt = np.arange(t0, t1, 1.0 / fs)
    if len(t) < 2:
        return tt, np.zeros((len(tt), 3)), np.zeros(len(tt), bool)
    raw_fs = (len(t) - 1) / max(t[-1] - t[0], 1e-6)
    if raw_fs > 2 * fs:   # anti-alias before decimating
        sos = butter(4, 0.4 * fs, fs=raw_fs, output='sos'); v = sosfiltfilt(sos, v, axis=0)
    out = np.stack([np.interp(tt, t, v[:, i]) for i in range(3)], 1)
    # mark samples that fall into raw-data gaps > 1 s (missed data / suspend)
    idx = np.searchsorted(t, tt).clip(1, len(t) - 1)
    gap = (t[idx] - t[idx - 1]) > 1.0
    return tt, out, gap

def bp(x, lo=0.13, hi=0.70, fs=FS, order=2):
    return sosfiltfilt(butter(order, [lo, hi], btype='band', fs=fs, output='sos'), x, axis=0)

def upper_envelope(x, fs=FS, min_dist_s=1.0):
    pk, _ = find_peaks(x, distance=max(1, int(min_dist_s * fs)))
    if len(pk) < 2:
        return np.zeros_like(x)
    return np.interp(np.arange(len(x)), pk, x[pk])

def hayano_events(sig3, valid, fs=FS, thr=0.35, dmin=10, dmax=90):
    """Hayano 2024. sig3: (N,3) accel or gyro at fs. valid: bool mask (False = movement / gap)."""
    b = bp(sig3)
    R = np.sqrt((b ** 2).sum(1))
    rect = np.abs(bp(R))
    env = upper_envelope(rect, fs)
    fast = uniform_filter1d(env, int(3 * fs))
    slow = uniform_filter1d(env, int(30 * fs))
    below = np.append(fast < slow, False)
    ev = []; s = None
    for i, v in enumerate(below):
        if v and s is None: s = i
        if not v and s is not None:
            L = (i - s) / fs
            if dmin <= L <= dmax:
                area = (slow[s:i] - fast[s:i]).sum(); auc = slow[s:i].sum()
                frac = area / auc if auc > 0 else 0
                if frac > thr:
                    ev.append({'i0': s, 'i1': i, 'dur': L, 'drop': round(float(frac), 3), 'valid': bool(valid[s:i].all())})
            s = None
    return ev, rect, env, fast, slow

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('slg'); ap.add_argument('-o', '--out', default=None, help='output prefix (default: input path without .slg)')
    ap.add_argument('--threshold', type=float, default=0.35, help='Hayano drop threshold (fraction of slow-trend area)')
    ap.add_argument('--move-gyro', type=float, default=30.0, help='deg/s gyro norm (after 1 Hz low-pass) marking movement')
    ap.add_argument('--move-jerk', type=float, default=1.0, help='m/s^3 accel-magnitude derivative marking movement')
    ap.add_argument('--wake-std', type=float, default=0.25, help='m/s^2: 5 s std of |a| above this = moving window (matches sleeplogd)')
    args = ap.parse_args()
    import matplotlib; matplotlib.use('Agg'); import matplotlib.pyplot as plt

    d = load_slg(args.slg); prefix = args.out or (args.slg[:-4] if args.slg.endswith('.slg') else args.slg)
    ta, va = d['acc']; tg, vg = d['gyr']
    if len(ta) < 300: sys.exit('too few accelerometer samples (%d)' % len(ta))
    dur = ta[-1] - ta[0]
    fs_acc = (len(ta) - 1) / dur; fs_gyr = (len(tg) - 1) / (tg[-1] - tg[0]) if len(tg) > 1 else 0
    t, a, gap_a = resample(ta, va, ta[0], ta[-1])
    have_gyr = len(tg) > 100
    if have_gyr: _, g, gap_g = resample(tg, vg, ta[0], ta[-1])
    else: g = np.zeros_like(a); gap_g = np.zeros(len(t), bool)
    gaps = gap_a | gap_g
    hours = dur / 3600

    # ---- movement mask
    gn = np.linalg.norm(sosfiltfilt(butter(2, 1.0, fs=FS, output='sos'), g, axis=0), axis=1)
    amag = np.linalg.norm(a, axis=1)
    jerk = np.abs(np.gradient(amag) * FS)
    moving_raw = (gn > args.move_gyro) | (jerk > args.move_jerk)
    moving = binary_dilation(moving_raw, iterations=int(10 * FS))      # +-10 s around movement
    valid = ~(moving | gaps)

    # ---- Hayano REI
    ev_a, rect_a, env_a, fast_a, slow_a = hayano_events(a, valid, thr=args.threshold)
    if have_gyr: ev_g, rect_g, env_g, fast_g, slow_g = hayano_events(g, valid, thr=args.threshold)
    else: ev_g = []
    def rei(ev, only_valid): return len([e for e in ev if e['valid'] or not only_valid]) / hours if hours > 0 else 0

    # ---- breathing rate per still 60 s epoch (spectral peak of PCA-projected band signal)
    band = bp(a, 0.1, 0.7)
    X = band[valid] if valid.sum() > 300 else band
    w, V = np.linalg.eigh(np.cov(X.T)); pc = V[:, -1]; sig = band @ pc
    win, hop = int(60 * FS), int(30 * FS)
    rate = []
    for s in range(0, len(sig) - win + 1, hop):
        if valid[s:s + win].mean() < 0.9: continue
        f, p = welch(sig[s:s + win], fs=FS, nperseg=win)
        m = (f >= 0.1) & (f <= 0.7)
        k = np.argmax(p[m]); q = p[m][k] / (p[m].sum() + 1e-15)
        rate.append((t[s + win // 2], f[m][k] * 60, q))
    rate = np.array(rate) if rate else np.zeros((0, 3))
    good_rate = rate[rate[:, 2] > 0.15] if len(rate) else rate

    # ---- minute activity, sleep/wake, wrist orientation
    mins = []
    n5 = int(5 * FS)
    for s in range(0, len(t) - int(60 * FS) + 1, int(60 * FS)):
        seg = amag[s:s + int(60 * FS)]
        stds = [seg[i:i + n5].std() for i in range(0, len(seg) - n5 + 1, n5)]
        movingw = sum(x > args.wake_std for x in stds)
        gv = a[s:s + int(60 * FS)].mean(0); gv = gv / (np.linalg.norm(gv) + 1e-9)
        tilt = np.degrees(np.arccos(np.clip(gv[2], -1, 1)))
        orient = 'face-up' if tilt < 45 else ('face-down' if tilt > 135 else ('side+x' if gv[0] > 0 else 'side-x') if abs(gv[0]) > abs(gv[1]) else ('side+y' if gv[1] > 0 else 'side-y'))
        mins.append({'t': float(t[s]), 'activity': float(np.mean(stds)), 'moving_windows': int(movingw), 'wake': bool(movingw >= 3), 'orientation': orient})
    wake_min = sum(m['wake'] for m in mins); orient_counts = {}
    for m in mins: orient_counts[m['orientation']] = orient_counts.get(m['orientation'], 0) + 1

    # ---- secondary: midibody/Sleep_monitor breath detector port (10 Hz, Z-like axis = PCA axis)
    lp = 0.0; buf = []; high = False; last_b = -1e9; ub = []
    xs = np.arange(10) - 4.5; den = (xs ** 2).sum()
    raw_axis = sosfiltfilt(butter(2, 1.0, fs=FS, output='sos'), a @ pc)
    slope_scale = np.percentile(np.abs(np.convolve(raw_axis, xs[::-1] / den, 'same')[valid]), 90) if valid.any() else 1
    gain = 0.8 / slope_scale if slope_scale > 0 else 1        # auto-gain: upstream thresholds assume chest-level signal
    for i in range(len(t)):
        if not valid[i]: high = False; continue
        lp = 0.7 * raw_axis[i] * gain + 0.3 * lp
        buf.append(lp); buf = buf[-10:]
        dd = 0.0 if len(buf) < 10 else -float(np.dot(xs, buf) / den)
        if not high and dd > 0.5:
            if t[i] - last_b > 2.0: ub.append(t[i]); last_b = t[i]
            high = True
        elif high and dd < -0.3: high = False

    tb, cap, cur = d['batt']
    batt_pph = (cap[0] - cap[-1]) / ((tb[-1] - tb[0]) / 3600) if len(tb) >= 2 and tb[-1] - tb[0] > 600 else None
    events = [{'sensor': 'acc', 't': float(t[e['i0']]), 'dur_s': e['dur'], 'drop': e['drop'], 'during_stillness': e['valid']} for e in ev_a] + \
             [{'sensor': 'gyro', 't': float(t[e['i0']]), 'dur_s': e['dur'], 'drop': e['drop'], 'during_stillness': e['valid']} for e in ev_g]
    events.sort(key=lambda e: e['t'])
    summary = {
        'file': args.slg, 'start_local': __import__('datetime').datetime.fromtimestamp(ta[0]).isoformat(timespec='seconds'),
        'duration_h': round(hours, 2), 'acc_rate_hz': round(fs_acc, 1), 'gyr_rate_hz': round(fs_gyr, 1),
        'data_gaps_s': round(float(gaps.sum() / FS), 1), 'preroll_samples_excluded': d['n_preroll'],
        'still_fraction': round(float(valid.mean()), 3),
        'REI_acc_per_h': round(rei(ev_a, True), 1), 'REI_gyro_per_h': round(rei(ev_g, True), 1),
        'REI_acc_all_per_h': round(rei(ev_a, False), 1), 'REI_gyro_all_per_h': round(rei(ev_g, False), 1),
        'REI_mean_per_h': round((rei(ev_a, True) + (rei(ev_g, True) if have_gyr else rei(ev_a, True))) / 2, 1),
        'hayano_threshold': args.threshold,
        'breathing_rate_median_bpm': round(float(np.median(good_rate[:, 1])), 1) if len(good_rate) else None,
        'breathing_rate_epochs': int(len(good_rate)), 'breathing_rate_epochs_total': int(len(rate)),
        'wake_minutes': int(wake_min), 'minutes': len(mins), 'orientation_minutes': orient_counts,
        'sleepmonitor_port_breaths': len(ub),
        'battery_start_pct': float(cap[0]) if len(cap) else None, 'battery_end_pct': float(cap[-1]) if len(cap) else None,
        'battery_pct_per_h': round(batt_pph, 2) if batt_pph is not None else None,
        'note': 'Screening estimate only (Hayano 2024 REI; AHI>=15 roughly corresponds to REI in the low teens in that study). Not a diagnosis.',
    }
    json.dump({'summary': summary, 'events': events, 'minutes': mins,
               'breathing_rate': [{'t': float(x), 'bpm': round(float(y), 1), 'quality': round(float(q), 3)} for x, y, q in rate]},
              open(prefix + '-analysis.json', 'w'), indent=1)

    tr = (t - t[0]) / 60
    nplot = 6 if have_gyr else 5
    fig, ax = plt.subplots(nplot, 1, figsize=(16, 2.4 * nplot), sharex=True)
    ax[0].plot(tr, a, lw=.5); ax[0].set_ylabel('acc m/s²')
    ax[0].fill_between(tr, a.min(), a.max(), where=~valid, color='r', alpha=.12, step='mid')
    def hay(axh, rect, fast, slow, ev, label):
        axh.plot(tr, rect, color='c', lw=.4); axh.plot(tr, slow, 'b', lw=1); axh.plot(tr, fast, 'm', lw=.8)
        for e in ev: axh.axvspan(tr[e['i0']], tr[min(e['i1'], len(tr) - 1)], color='r' if e['valid'] else 'grey', alpha=.3)
        top = np.percentile(rect, 99.5) if len(rect) else 1; axh.set_ylim(0, top * 1.1); axh.set_ylabel(label)
    hay(ax[1], rect_a, fast_a, slow_a, ev_a, 'acc resp. (Hayano)')
    k = 2
    if have_gyr: hay(ax[2], rect_g, fast_g, slow_g, ev_g, 'gyro resp. (Hayano)'); k = 3
    if len(rate): ax[k].scatter((rate[:, 0] - t[0]) / 60, rate[:, 1], c=rate[:, 2], cmap='viridis', s=8)
    ax[k].set_ylabel('breaths/min'); ax[k].set_ylim(0, 45)
    mt = np.array([(m['t'] - t[0]) / 60 for m in mins]); act = np.array([m['activity'] for m in mins])
    if len(mins): ax[k + 1].bar(mt, act, width=1, color=['r' if m['wake'] else 'g' for m in mins], align='edge')
    ax[k + 1].set_ylabel('activity (red=wake)')
    ax[k + 2].plot(tr, gn, lw=.5); ax[k + 2].set_ylabel('gyro |w| °/s'); ax[k + 2].set_xlabel('minutes from start')
    fig.suptitle('%s  %s  %.1f h  REI acc %.1f/h gyro %.1f/h  breathing %s bpm  —  screening only, not a diagnosis' % (
        args.slg.split('/')[-1], summary['start_local'], hours, summary['REI_acc_per_h'], summary['REI_gyro_per_h'], summary['breathing_rate_median_bpm']))
    fig.tight_layout(); fig.savefig(prefix + '-plot.png', dpi=80)
    print(json.dumps(summary, indent=1))
    print('wrote', prefix + '-plot.png', prefix + '-analysis.json')

if __name__ == '__main__':
    main()
