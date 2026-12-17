#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""sleeplog-web.py - local, offline web app for viewing sleep sessions in ~/SleepLogs.

Serves http://127.0.0.1:8766 (loopback only) with Python's standard library only.
Reads: sleep-*.slg / *.slg.part, *-analysis.json, *-last_result.json, *.failed, *-summary.txt,
*-plot.png, watch-events.log / events.log, status.txt, sync.log, sync.err. Never writes into the
data directory. If a session has no analysis JSON but numpy/scipy are importable, the analysis is
computed in memory with analyze.py (never written back).

Usage: sleeplog-web.py [--dir ~/SleepLogs] [--port 8766] [--analyze PATH]
"""
import argparse, datetime, json, math, mimetypes, os, re, struct, sys, threading, time, traceback
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler
from urllib.parse import urlsplit, unquote

HERE = os.path.dirname(os.path.abspath(__file__))
SESSION_RE = re.compile(r'^(sleep-[0-9]{8}-[0-9]{6}|[A-Za-z0-9_.-]+?)\.slg(\.part)?$')
SAFE_NAME = re.compile(r'^[A-Za-z0-9_.-]+$')
REC = struct.Struct('<BBHfffq')
LOG_FILES = ['watch-events.log', 'events.log', 'status.txt', 'sync.log', 'sync.err']
STOP_REASONS = {0: 'manual / unknown', 1: 'put on charger', 2: 'sustained activity', 3: 'max session length'}

ARGS = None


def iso(t):
    try:
        return datetime.datetime.fromtimestamp(t).isoformat(timespec='seconds') if t else None
    except Exception:
        return None


def fnum(x, nd=3):
    if x is None:
        return None
    try:
        x = float(x)
    except Exception:
        return None
    if math.isnan(x) or math.isinf(x):
        return None
    return round(x, nd)


def read_json(path):
    try:
        with open(path) as f:
            return json.load(f)
    except Exception:
        return None


def read_text(path, limit=2_000_000):
    try:
        with open(path, 'rb') as f:
            b = f.read(limit + 1)
        s = b[:limit].decode('utf-8', 'replace')
        if len(b) > limit:
            s += '\n... (truncated)'
        return s
    except Exception:
        return None


def parse_slg(path):
    """Read the non-IMU records of an SLG1 v2 file (battery, markers, probe summaries) and span."""
    out = {'ok': False, 'error': None, 'battery': [], 'markers': [], 'probes': [], 'start': None, 'end': None,
           'preroll_start': None, 'n_acc': 0, 'n_gyr': 0, 'truncated_tail_bytes': 0, 'zero_records': 0}
    try:
        with open(path, 'rb') as f:
            raw = f.read()
    except Exception as e:
        out['error'] = 'cannot read: %s' % e
        return out
    if raw[:4] != b'SLG1' or len(raw) < 64:
        out['error'] = 'not an SLG1 file yet (too short or bad header)'
        return out
    ver = struct.unpack_from('<I', raw, 4)[0]
    if ver != 2:
        out['error'] = 'unsupported SLG version %d' % ver
        return out
    body = len(raw) - 64
    out['truncated_tail_bytes'] = body % 24
    n = body // 24
    first = last = pre = None
    for i in range(n):
        typ, flags, _pad, x, y, z, t = REC.unpack_from(raw, 64 + i * 24)
        if typ == 0 and t == 0:
            out['zero_records'] += 1
            continue
        ts = t / 1e6
        if typ in (1, 2):
            if typ == 1:
                out['n_acc'] += 1
            else:
                out['n_gyr'] += 1
            if flags & 1:
                if pre is None:
                    pre = ts
            else:
                if first is None or ts < first:
                    first = ts
                if last is None or ts > last:
                    last = ts
        elif typ == 3:
            out['battery'].append([ts, fnum(x, 1), fnum(y, 1), fnum(z, 0)])
        elif typ == 4:
            out['markers'].append({'t': ts, 'kind': 'start' if round(x) == 1 else ('stop' if round(x) == 2 else str(x)),
                                   'reason': int(round(y)), 'reason_text': STOP_REASONS.get(int(round(y))) if round(x) == 2 else None})
        elif typ == 5:
            out['probes'].append([ts, fnum(x, 4), fnum(y, 0), fnum(z, 1), 1 if flags & 1 else 0])
    out['start'], out['end'], out['preroll_start'] = first, last, pre
    out['ok'] = True
    return out


class Store:
    def __init__(self, root, analyze_path=None):
        self.root = os.path.abspath(os.path.expanduser(root))
        self.analyze_path = analyze_path
        self.lock = threading.Lock()
        self.cache = {}      # key -> (signature, value)
        self.computed = {}   # session -> (sig, result or error)

    # ---------- cache helpers
    def sig(self, *names):
        s = []
        for n in names:
            p = os.path.join(self.root, n)
            try:
                st = os.stat(p)
                s.append((n, st.st_mtime_ns, st.st_size))
            except OSError:
                s.append((n, None, None))
        return tuple(s)

    def cached(self, key, signature, fn):
        with self.lock:
            hit = self.cache.get(key)
            if hit and hit[0] == signature:
                return hit[1]
        val = fn()
        with self.lock:
            self.cache[key] = (signature, val)
        return val

    def listdir(self):
        try:
            return sorted(os.listdir(self.root))
        except OSError:
            return []

    # ---------- discovery
    def sessions(self):
        names = self.listdir()
        found = {}
        for n in names:
            m = SESSION_RE.match(n)
            if m and not n.endswith('.tmp'):
                sid = m.group(1)
                found.setdefault(sid, {})['part' if m.group(2) else 'slg'] = n
                continue
            for suf, key in (('-analysis.json', 'analysis'), ('-last_result.json', 'last_result'),
                             ('-summary.txt', 'summary_txt'), ('-plot.png', 'plot'), ('.failed', 'failed')):
                if n.endswith(suf) and n.startswith('sleep-'):
                    found.setdefault(n[:-len(suf)], {})[key] = n
        out = []
        for sid, files in found.items():
            out.append(self.session_summary(sid, files))
        out.sort(key=lambda s: (s.get('start') or '', s['id']), reverse=True)
        return out

    def session_summary(self, sid, files):
        slg = files.get('slg') or files.get('part')
        keys = [v for v in files.values()]
        signature = self.sig(*keys)

        def build():
            s = {'id': sid, 'files': files, 'partial': 'slg' not in files and 'part' in files,
                 'failed': 'failed' in files, 'analysed': False, 'start': None, 'end': None,
                 'duration_h': None, 'rei_mean': None, 'rei_acc': None, 'rei_gyro': None,
                 'breathing_median': None, 'still_fraction': None, 'wake_minutes': None, 'minutes': None,
                 'battery_start': None, 'battery_end': None, 'battery_pct_per_h': None, 'events_still': None,
                 'events_total': None, 'size_bytes': None, 'mtime': None, 'slg_error': None}
            if slg:
                try:
                    st = os.stat(os.path.join(self.root, slg))
                    s['size_bytes'] = st.st_size
                    s['mtime'] = iso(st.st_mtime)
                except OSError:
                    pass
            a = read_json(os.path.join(self.root, files['analysis'])) if 'analysis' in files else None
            if a and isinstance(a, dict) and 'summary' in a:
                sm = a['summary']
                s.update(analysed=True, start=sm.get('start_local'), duration_h=sm.get('duration_h'),
                         rei_mean=sm.get('REI_mean_per_h'), rei_acc=sm.get('REI_acc_per_h'), rei_gyro=sm.get('REI_gyro_per_h'),
                         breathing_median=sm.get('breathing_rate_median_bpm'), still_fraction=sm.get('still_fraction'),
                         wake_minutes=sm.get('wake_minutes'), minutes=sm.get('minutes'))
                ev = a.get('events') or []
                s['events_total'] = len(ev)
                s['events_still'] = len([e for e in ev if e.get('during_stillness')])
            lr = read_json(os.path.join(self.root, files['last_result'])) if 'last_result' in files else None
            if lr:
                s['last_result_ok'] = lr.get('ok')
                if not s['start']:
                    s['start'] = lr.get('start')
                if s['duration_h'] is None:
                    s['duration_h'] = lr.get('duration_h')
            if slg:
                p = self.cached(('slg', slg), self.sig(slg), lambda: parse_slg(os.path.join(self.root, slg)))
                s['slg_error'] = p['error']
                if p['ok']:
                    if not s['start'] and p['start']:
                        s['start'] = iso(p['start'])
                    if p['end']:
                        s['end'] = iso(p['end'])
                    if s['duration_h'] is None and p['start'] and p['end']:
                        s['duration_h'] = round((p['end'] - p['start']) / 3600, 2)
                    b = [r for r in p['battery']]
                    if b:
                        s['battery_start'] = b[0][1]
                        s['battery_end'] = b[-1][1]
                        stops = [m for m in p['markers'] if m['kind'] == 'stop']
                        s['stop_reason'] = stops[-1]['reason_text'] if stops else None
            if not s['start']:
                m = re.match(r'^sleep-(\d{8})-(\d{6})$', sid)
                if m:
                    try:
                        s['start'] = datetime.datetime.strptime(m.group(1) + m.group(2), '%Y%m%d%H%M%S').isoformat()
                    except ValueError:
                        pass
            if s['start'] and s['duration_h'] and not s['end']:
                try:
                    s['end'] = (datetime.datetime.fromisoformat(s['start']) + datetime.timedelta(hours=s['duration_h'])).isoformat(timespec='seconds')
                except Exception:
                    pass
            if s['partial']:
                s['status'] = 'partial (still recording or interrupted)'
            elif s['failed']:
                s['status'] = 'analysis failed'
            elif s['analysed']:
                s['status'] = 'analysed'
            elif slg:
                s['status'] = 'recorded, not analysed yet'
            else:
                s['status'] = 'analysis only (recording missing)'
            return s
        return self.cached(('summary', sid), signature, build)

    # ---------- detail
    def compute_analysis(self, sid, slg):
        path = self.analyze_path
        if not path or not os.path.exists(path):
            return None, 'no analysis JSON and analyze.py not found'
        signature = self.sig(slg)
        with self.lock:
            hit = self.computed.get(sid)
            if hit and hit[0] == signature:
                return hit[1]
        try:
            import importlib.util, io, contextlib
            spec = importlib.util.spec_from_file_location('slg_analyze_%d' % time.time_ns(), path)
            mod = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(mod)
            import tempfile
            with tempfile.TemporaryDirectory() as td:
                prefix = os.path.join(td, 'a')
                argv = sys.argv
                sys.argv = ['analyze.py', os.path.join(self.root, slg), '-o', prefix]
                try:
                    with contextlib.redirect_stdout(io.StringIO()):
                        mod.main()
                finally:
                    sys.argv = argv
                res = (read_json(prefix + '-analysis.json'), None)
        except SystemExit as e:
            res = (None, 'analyze.py: %s' % e)
        except Exception as e:
            res = (None, 'analysis unavailable: %s' % e)
        with self.lock:
            self.computed[sid] = (signature, res)
        return res

    def detail(self, sid):
        if not SAFE_NAME.match(sid):
            return None
        allf = {s['id']: s for s in self.sessions()}
        if sid not in allf:
            return None
        summ = allf[sid]
        files = summ['files']
        slg = files.get('slg') or files.get('part')
        d = {'summary': summ, 'analysis': None, 'analysis_source': None, 'analysis_error': None,
             'battery': [], 'markers': [], 'probes': [], 'slg': None}
        a = read_json(os.path.join(self.root, files['analysis'])) if 'analysis' in files else None
        if a:
            d['analysis'], d['analysis_source'] = a, files['analysis']
        elif slg and not summ['partial']:
            a, err = self.compute_analysis(sid, slg)
            if a:
                d['analysis'], d['analysis_source'] = a, 'computed in memory by analyze.py'
            else:
                d['analysis_error'] = err
        if slg:
            p = self.cached(('slg', slg), self.sig(slg), lambda: parse_slg(os.path.join(self.root, slg)))
            d['battery'] = p['battery']
            d['markers'] = p['markers']
            d['probes'] = p['probes']
            d['slg'] = {k: p[k] for k in ('ok', 'error', 'start', 'end', 'preroll_start', 'n_acc', 'n_gyr', 'truncated_tail_bytes', 'zero_records')}
            d['slg']['start_iso'] = iso(p['start']) if p['start'] else None
            d['slg']['end_iso'] = iso(p['end']) if p['end'] else None
        if 'summary_txt' in files:
            d['summary_txt'] = read_text(os.path.join(self.root, files['summary_txt']))
        if 'last_result' in files:
            d['last_result'] = read_json(os.path.join(self.root, files['last_result']))
        d['has_plot'] = 'plot' in files
        return d

    def logs(self):
        out = []
        names = self.listdir()
        for n in LOG_FILES + [x for x in names if x.endswith('.log') and x not in LOG_FILES]:
            if n in names:
                p = os.path.join(self.root, n)
                try:
                    st = os.stat(p)
                except OSError:
                    continue
                out.append({'name': n, 'size': st.st_size, 'mtime': iso(st.st_mtime), 'text': read_text(p)})
        return out

    def overview(self):
        ss = self.sessions()
        logs = []
        names = self.listdir()
        for n in LOG_FILES:
            if n in names:
                try:
                    st = os.stat(os.path.join(self.root, n))
                    logs.append({'name': n, 'size': st.st_size, 'mtime': iso(st.st_mtime)})
                except OSError:
                    pass
        done = [s for s in ss if s['analysed']]
        return {'dir': self.root, 'dir_exists': os.path.isdir(self.root), 'generated': datetime.datetime.now().isoformat(timespec='seconds'),
                'sessions': ss, 'logs': logs, 'other_files': [n for n in names if not n.startswith('.')],
                'counts': {'total': len(ss), 'analysed': len(done), 'partial': len([s for s in ss if s['partial']])},
                'sync_available': os.path.exists(sync_script()) if sync_script() else False}


def sync_script():
    cands = [os.path.join(os.path.expanduser('~/Library/Application Support/asteroid-sleep-monitor'), 'sleeplog-sync.sh'),
             os.path.join(HERE, '..', 'mac', 'sleeplog-sync.sh')]
    for c in cands:
        if os.path.isfile(c):
            return c
    return None


STORE = None
SYNC_LOCK = threading.Lock()


class H(BaseHTTPRequestHandler):
    server_version = 'sleeplog-web/1.0'

    def log_message(self, fmt, *args):
        sys.stderr.write('%s %s\n' % (datetime.datetime.now().strftime('%F %T'), fmt % args))

    def host_ok(self):
        h = (self.headers.get('Host') or '').split(':')[0].strip('[]')
        return h in ('127.0.0.1', 'localhost', '::1')

    def send(self, code, body, ctype='application/json; charset=utf-8', extra=None):
        if isinstance(body, (dict, list)):
            body = json.dumps(body, allow_nan=False).encode()
        elif isinstance(body, str):
            body = body.encode()
        self.send_response(code)
        self.send_header('Content-Type', ctype)
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Cache-Control', 'no-store')
        self.send_header('X-Content-Type-Options', 'nosniff')
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()
        if self.command != 'HEAD':
            self.wfile.write(body)

    def do_HEAD(self):
        self.do_GET()

    def do_GET(self):
        if not self.host_ok():
            return self.send(403, {'error': 'forbidden host'})
        path = unquote(urlsplit(self.path).path)
        try:
            if path in ('/', '/index.html'):
                with open(os.path.join(HERE, 'index.html'), 'rb') as f:
                    return self.send(200, f.read(), 'text/html; charset=utf-8')
            if path == '/api/sessions':
                return self.send(200, STORE.overview())
            if path.startswith('/api/session/'):
                d = STORE.detail(path[len('/api/session/'):])
                return self.send(200, d) if d else self.send(404, {'error': 'no such session'})
            if path == '/api/logs':
                return self.send(200, {'logs': STORE.logs()})
            if path.startswith('/plot/'):
                name = path[len('/plot/'):]
                if SAFE_NAME.match(name) and name.endswith('-plot.png') and name in STORE.listdir():
                    with open(os.path.join(STORE.root, name), 'rb') as f:
                        return self.send(200, f.read(), 'image/png')
                return self.send(404, {'error': 'not found'})
            if path == '/api/health':
                return self.send(200, {'ok': True, 'dir': STORE.root})
            return self.send(404, {'error': 'not found'})
        except Exception as e:
            traceback.print_exc()
            return self.send(500, {'error': str(e)})

    def do_POST(self):
        if not self.host_ok():
            return self.send(403, {'error': 'forbidden host'})
        path = urlsplit(self.path).path
        if path == '/api/sync':
            sc = sync_script()
            if not sc:
                return self.send(200, {'ok': False, 'message': 'sync script not installed'})
            if not SYNC_LOCK.acquire(blocking=False):
                return self.send(200, {'ok': False, 'message': 'sync already running'})
            try:
                import subprocess
                env = dict(os.environ)
                env['SLEEPLOG_OUT'] = STORE.root
                r = subprocess.run(['/bin/bash', sc], capture_output=True, timeout=240, env=env)
                return self.send(200, {'ok': r.returncode == 0, 'message': 'sync finished' if r.returncode == 0 else 'sync exited %d' % r.returncode})
            except Exception as e:
                return self.send(200, {'ok': False, 'message': 'sync error: %s' % e})
            finally:
                SYNC_LOCK.release()
        return self.send(404, {'error': 'not found'})


def main():
    global STORE, ARGS
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--dir', default=os.environ.get('SLEEPLOG_OUT', '~/SleepLogs'))
    ap.add_argument('--port', type=int, default=int(os.environ.get('SLEEPLOG_WEB_PORT', '8766')))
    ap.add_argument('--analyze', default=None, help='path to analyze.py (default: next to this script or ../analysis/analyze.py)')
    ARGS = ap.parse_args()
    an = ARGS.analyze
    if not an:
        for c in (os.path.join(HERE, 'analyze.py'), os.path.join(HERE, '..', 'analysis', 'analyze.py')):
            if os.path.exists(c):
                an = c
                break
    STORE = Store(ARGS.dir, an)
    srv = ThreadingHTTPServer(('127.0.0.1', ARGS.port), H)
    srv.daemon_threads = True
    print('sleeplog-web serving %s on http://127.0.0.1:%d' % (STORE.root, ARGS.port), flush=True)
    srv.serve_forever()


if __name__ == '__main__':
    main()
