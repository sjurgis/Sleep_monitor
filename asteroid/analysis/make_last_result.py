#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""make_last_result.py SESSION.slg ANALYSIS.json OUT.json [ok|failed]
Builds the small last_result.json that the Mac sync pushes to the watch (~/sleeplog/last_result.json)
for the on-watch "Sleep" app."""
import sys, json, struct, datetime, os

slg, aj, out = sys.argv[1], sys.argv[2], sys.argv[3]
ok = (sys.argv[4] if len(sys.argv) > 4 else 'ok') == 'ok'
name = os.path.basename(slg)
REC = 24
with open(slg, 'rb') as f:
    raw = f.read()
n = (len(raw) - 64) // REC
first = last = None
for i in range(n):
    off = 64 + i * REC
    typ, flags = raw[off], raw[off + 1]
    if typ in (1, 2) and not (flags & 1):
        t = struct.unpack_from('<q', raw, off + 16)[0] / 1e6
        if first is None: first = t
        last = t
iso = lambda t: datetime.datetime.fromtimestamp(t).isoformat(timespec='seconds') if t else None
res = {'session': name, 'start': iso(first), 'end': iso(last),
       'duration_h': round((last - first) / 3600, 2) if first and last else None,
       'ok': ok, 'generated': datetime.datetime.now().isoformat(timespec='seconds')}
if ok:
    try:
        s = json.load(open(aj))['summary']
        for k_out, k_in in (('rei_mean_per_h', 'REI_mean_per_h'), ('rei_acc_per_h', 'REI_acc_per_h'),
                            ('rei_gyro_per_h', 'REI_gyro_per_h'), ('breathing_rate_median_bpm', 'breathing_rate_median_bpm'),
                            ('still_fraction', 'still_fraction'), ('wake_minutes', 'wake_minutes')):
            res[k_out] = s.get(k_in)
        if s.get('start_local'): res['start'] = s['start_local']
    except Exception as e:
        res['ok'] = False; res['error'] = str(e)[:120]
json.dump(res, open(out + '.tmp', 'w'), indent=1)
os.replace(out + '.tmp', out)
print(json.dumps(res))
