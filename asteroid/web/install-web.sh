#!/bin/bash
# install-web.sh - local web app for viewing ~/SleepLogs (launchd user agent com.asteroid.sleeplog-web)
# Serves http://127.0.0.1:8766 (loopback only), starts at login and restarts if it exits.
# Disable/uninstall:  launchctl bootout gui/$(id -u)/com.asteroid.sleeplog-web && rm ~/Library/LaunchAgents/com.asteroid.sleeplog-web.plist
set -e
SRC="$(cd "$(dirname "$0")" && pwd)"
APPDIR="$HOME/Library/Application Support/asteroid-sleep-monitor"
PORT="${SLEEPLOG_WEB_PORT:-8766}"
mkdir -p "$APPDIR/web" "$HOME/SleepLogs" "$HOME/Library/LaunchAgents"
cp "$SRC/sleeplog-web.py" "$SRC/index.html" "$APPDIR/web/"
chmod +x "$APPDIR/web/sleeplog-web.py"
# analyze.py lets sessions without an analysis JSON be analysed in memory (read-only)
if [ -f "$SRC/../analysis/analyze.py" ]; then cp "$SRC/../analysis/analyze.py" "$APPDIR/web/"; elif [ -f "$APPDIR/analyze.py" ]; then cp "$APPDIR/analyze.py" "$APPDIR/web/"; fi
# use the analysis venv if present (lets un-analysed sessions be analysed in memory), else system python3
PY="$APPDIR/venv/bin/python"
[ -x "$PY" ] || PY="$(command -v python3)"
"$PY" -c 'import http.server; print("python ok:", __import__("sys").version.split()[0])'
PL="$HOME/Library/LaunchAgents/com.asteroid.sleeplog-web.plist"
cat > "$PL" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>Label</key><string>com.asteroid.sleeplog-web</string>
  <key>ProgramArguments</key><array><string>$PY</string><string>$APPDIR/web/sleeplog-web.py</string><string>--dir</string><string>$HOME/SleepLogs</string><string>--port</string><string>$PORT</string></array>
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
  <key>ProcessType</key><string>Background</string>
  <key>StandardOutPath</key><string>$APPDIR/web/web.log</string>
  <key>StandardErrorPath</key><string>$APPDIR/web/web.log</string>
</dict></plist>
EOF
launchctl bootout gui/$(id -u)/com.asteroid.sleeplog-web 2>/dev/null || true
sleep 1
launchctl bootstrap gui/$(id -u) "$PL"
for i in 1 2 3 4 5 6 7 8 9 10; do
  if curl -s -o /dev/null "http://127.0.0.1:$PORT/api/health"; then break; fi
  sleep 1
done
echo "installed: open http://127.0.0.1:$PORT  (log: $APPDIR/web/web.log)"
curl -s "http://127.0.0.1:$PORT/api/sessions" | "$PY" -c 'import json,sys; d=json.load(sys.stdin); print("sessions:", d["counts"], "logs:", [l["name"] for l in d["logs"]]); [print(" ", s["id"], s["status"], s["start"], s["duration_h"], "h REI", s["rei_mean"], "breathing", s["breathing_median"]) for s in d["sessions"]]'
