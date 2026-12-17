#!/bin/bash
# install-mac.sh - automatic pull + analysis of watch sleep sessions on macOS (launchd job, every 15 min)
# Disable/uninstall:  launchctl bootout gui/$(id -u)/com.asteroid.sleeplog-sync && rm ~/Library/LaunchAgents/com.asteroid.sleeplog-sync.plist
set -e
SRC="$(cd "$(dirname "$0")/.." && pwd)"
APPDIR="$HOME/Library/Application Support/asteroid-sleep-monitor"
mkdir -p "$APPDIR" "$HOME/SleepLogs" "$HOME/Library/LaunchAgents"
cp "$SRC/analysis/analyze.py" "$SRC/analysis/make_last_result.py" "$SRC/mac/sleeplog-sync.sh" "$APPDIR/"
chmod +x "$APPDIR/sleeplog-sync.sh"
PYBIN="${PYBIN:-$(command -v python3)}"
[ -x "$APPDIR/venv/bin/python" ] || "$PYBIN" -m venv "$APPDIR/venv"
"$APPDIR/venv/bin/pip" install -q --upgrade pip numpy scipy matplotlib
"$APPDIR/venv/bin/python" -c 'import numpy, scipy, matplotlib; print("python deps ok")'
PL="$HOME/Library/LaunchAgents/com.asteroid.sleeplog-sync.plist"
cat > "$PL" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>Label</key><string>com.asteroid.sleeplog-sync</string>
  <key>ProgramArguments</key><array><string>/bin/bash</string><string>$APPDIR/sleeplog-sync.sh</string></array>
  <key>StartInterval</key><integer>900</integer>
  <key>RunAtLoad</key><true/>
  <key>StandardErrorPath</key><string>$HOME/SleepLogs/sync.err</string>
</dict></plist>
EOF
launchctl bootout gui/$(id -u)/com.asteroid.sleeplog-sync 2>/dev/null || true
launchctl bootstrap gui/$(id -u) "$PL"
echo "installed: sessions, plots and summaries land in ~/SleepLogs (log: ~/SleepLogs/sync.log)"
# local web viewer for ~/SleepLogs (http://127.0.0.1:8765), optional
[ -f "$SRC/web/install-web.sh" ] && bash "$SRC/web/install-web.sh"
