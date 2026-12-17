# Sleep web app (local)

A small, offline viewer for the sleep sessions in `~/SleepLogs`. It is served by
`sleeplog-web.py` (Python standard library only, no CDN) on `127.0.0.1` only.

## Install (macOS)

    bash asteroid/web/install-web.sh

Installs the files to `~/Library/Application Support/asteroid-sleep-monitor/web/` and a launchd user
agent `com.asteroid.sleeplog-web` that starts at login and restarts if it exits. Then open
<http://127.0.0.1:8766>. Set `SLEEPLOG_WEB_PORT` before installing to use another port.

Uninstall: `launchctl bootout gui/$(id -u)/com.asteroid.sleeplog-web && rm ~/Library/LaunchAgents/com.asteroid.sleeplog-web.plist`

## What it shows

- Sidebar: every session found in `~/SleepLogs` (`sleep-*.slg`, `*.slg.part`, analysis/last-result JSON,
  `.failed` markers), plus Overview and Logs.
- Overview: nights, average duration, Hayano REI and breathing rate, trend strip, session table.
- Night: REI (mean/acc/gyro), event counts, breathing, still time, wake minutes, data gaps, battery;
  breathing-rate, activity/sleep-wake, wrist-orientation, battery %/current and motion-probe charts
  (scroll = zoom, drag = pan, double-click = reset, hover = details; apnea/hypopnea-like events are
  shaded, movement-flagged ones in grey); event table; the analyze.py PNG and summary text.
- Logs: `watch-events.log` (the logger's events.log copied by the Mac sync), `status.txt`, `sync.log`, `sync.err`.
- "Sync watch" runs the existing `sleeplog-sync.sh` (pull + analyse) on demand; "Refresh" re-reads the folder.
  The page also re-reads the folder every minute. The app never writes into `~/SleepLogs`.

Endpoints: `/api/sessions`, `/api/session/<id>`, `/api/logs`, `/api/health`, `/plot/<id>-plot.png`, `POST /api/sync`.

Screening estimates only (Hayano et al. 2024 wrist REI). Not a medical device or diagnosis.
