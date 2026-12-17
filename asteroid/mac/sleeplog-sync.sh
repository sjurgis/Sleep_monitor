#!/bin/bash
# sleeplog-sync.sh - pull finished sleep sessions from the watch and analyse them (run by launchd every 15 min)
# SPDX-License-Identifier: AGPL-3.0-or-later
WATCH="${SLEEPLOG_WATCH:-ceres@10.0.0.61}"
KEY="${SLEEPLOG_KEY:-$HOME/.ssh/id_ed25519}"
APPDIR="$HOME/Library/Application Support/asteroid-sleep-monitor"
OUT="${SLEEPLOG_OUT:-$HOME/SleepLogs}"
PY="$APPDIR/venv/bin/python"
SSHO=(-i "$KEY" -o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new)
mkdir -p "$OUT"
log() { echo "$(date '+%F %T') $*" >> "$OUT/sync.log"; }

# watch reachable? (usually only on home WiFi and while awake, e.g. on the charger)
ssh "${SSHO[@]}" "$WATCH" true 2>/dev/null || exit 0
# only finished sessions (*.slg; an in-progress session is *.slg.part)
for f in $(ssh "${SSHO[@]}" "$WATCH" 'ls sleeplog/ 2>/dev/null' | grep -E '^sleep-[0-9-]+\.slg$'); do
  [ -f "$OUT/$f" ] && continue
  if scp -q "${SSHO[@]}" "$WATCH:sleeplog/$f" "$OUT/$f.tmp"; then
    mv "$OUT/$f.tmp" "$OUT/$f"; log "pulled $f ($(stat -f %z "$OUT/$f") bytes)"
  else
    rm -f "$OUT/$f.tmp"; log "pull failed $f"
  fi
done
# keep the daemon's event log too (probe history: tuning + battery estimates)
scp -q "${SSHO[@]}" "$WATCH:sleeplog/events.log" "$OUT/watch-events.log" 2>/dev/null
# analyse anything new
for f in "$OUT"/sleep-*.slg; do
  [ -e "$f" ] || continue
  b="${f%.slg}"
  [ -f "$b-plot.png" ] || [ -f "$b.failed" ] && continue
  if "$PY" "$APPDIR/analyze.py" "$f" > "$b-summary.txt" 2>&1; then
    log "analysed $(basename "$f"): $(grep -E 'REI_mean_per_h|duration_h' "$b-summary.txt" | tr -d ' ,\n')"
    osascript -e "display notification \"$(grep -E 'duration_h|REI_acc_per_h|breathing_rate_median' "$b-summary.txt" | tr -d '",' | tr '\n' ' ')\" with title \"Sleep session analysed\"" 2>/dev/null
  else
    log "analysis failed $(basename "$f") (see $b-summary.txt)"; touch "$b.failed"
  fi
done
