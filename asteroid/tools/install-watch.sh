#!/bin/bash
# install-watch.sh [adb-serial-or-ip:port] - install/upgrade the sleep logger (sleeplogd) AND the on-watch "Sleep" app
# via root adb in one run; runs a 150 s logger state-machine self-test unless SKIP_TEST=1, then enables the service.
# Layout expected: <bundle>/sleeplogd, <bundle>/asteroid-sleep, <bundle>/asteroid/{systemd,tools,app}
set -e
D="$(cd "$(dirname "$0")/../.." && pwd)"   # bundle root containing sleeplogd + asteroid-sleep + asteroid/
S="${1:-48f8908}"
A() { /opt/homebrew/bin/adb -s "$S" "$@"; }
P() { A shell "$@"; }

# ---------- logger ----------
P 'systemctl stop sleeplogd 2>/dev/null; true'
A push "$D/sleeplogd" /usr/bin/sleeplogd
A push "$D/asteroid/systemd/sleeplogd.service" /etc/systemd/system/sleeplogd.service
A push "$D/asteroid/systemd/sleeplogd.conf" /tmp/sleeplogd.conf.default
A push "$D/asteroid/tools/autotest.conf" /home/ceres/sleeplog/autotest.conf
A push "$D/asteroid/tools/autotest.sh" /usr/bin/sleeplog-autotest
P 'chmod 755 /usr/bin/sleeplogd /usr/bin/sleeplog-autotest; [ -f /etc/sleeplogd.conf ] || cp /tmp/sleeplogd.conf.default /etc/sleeplogd.conf; mkdir -p /home/ceres/sleeplog; chown ceres:ceres /home/ceres/sleeplog; systemctl daemon-reload'

# ---------- Sleep app ----------
if [ -f "$D/asteroid-sleep" ]; then
  A push "$D/asteroid-sleep" /usr/bin/asteroid-sleep
  A push "$D/asteroid/app/asteroid-sleep.desktop" /usr/share/applications/asteroid-sleep.desktop
  P 'mkdir -p /usr/share/icons/asteroid'
  A push "$D/asteroid/app/asteroid-sleep.svg" /usr/share/icons/asteroid/asteroid-sleep.svg
  P 'chmod 755 /usr/bin/asteroid-sleep; chmod 644 /usr/share/applications/asteroid-sleep.desktop /usr/share/icons/asteroid/asteroid-sleep.svg; ldd /usr/bin/asteroid-sleep 2>/dev/null | grep -i "not found" && echo "WARNING: missing libraries" || echo "Sleep app installed (appears in the launcher; restart the UI with: systemctl restart user@1000)"'
else
  echo "note: $D/asteroid-sleep missing - app not installed"
fi

if [ "${SKIP_TEST:-0}" != 1 ]; then
  P 'setsid /usr/bin/sleeplog-autotest 150 </dev/null >/dev/null 2>&1 &'
  sleep 160
  P 'cat /home/ceres/sleeplog/autotest.out; ls -la /home/ceres/sleeplog/test; cat /home/ceres/sleeplog/test/events.log'
fi
P 'systemctl enable --now sleeplogd && sleep 3 && systemctl is-active sleeplogd && cat /home/ceres/sleeplog/status.txt && tail -n 3 /home/ceres/sleeplog/events.log'
