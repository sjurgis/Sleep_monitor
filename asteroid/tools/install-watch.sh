#!/bin/bash
# install-watch.sh [adb-serial-or-ip:port] - install/upgrade sleeplogd on the watch via root adb, run a 150 s state-machine self-test, enable the service
set -e
D="$(cd "$(dirname "$0")/../.." && pwd)"   # folder containing sleeplogd + asteroid/
S="${1:-48f8908}"
A() { /opt/homebrew/bin/adb -s "$S" "$@"; }
A shell 'systemctl stop sleeplogd 2>/dev/null; true'
A push "$D/sleeplogd" /usr/bin/sleeplogd
A push "$D/asteroid/systemd/sleeplogd.service" /etc/systemd/system/sleeplogd.service
A push "$D/asteroid/systemd/sleeplogd.conf" /tmp/sleeplogd.conf.default
A push "$D/asteroid/tools/autotest.conf" /home/ceres/sleeplog/autotest.conf
A push "$D/asteroid/tools/autotest.sh" /usr/bin/sleeplog-autotest
A shell 'chmod 755 /usr/bin/sleeplogd /usr/bin/sleeplog-autotest; [ -f /etc/sleeplogd.conf ] || cp /tmp/sleeplogd.conf.default /etc/sleeplogd.conf; mkdir -p /home/ceres/sleeplog; chown ceres:ceres /home/ceres/sleeplog; systemctl daemon-reload'
if [ "${SKIP_TEST:-0}" != 1 ]; then
  A shell 'setsid /usr/bin/sleeplog-autotest 150 </dev/null >/dev/null 2>&1 &'
  sleep 160
  A shell 'cat /home/ceres/sleeplog/autotest.out; ls -la /home/ceres/sleeplog/test; cat /home/ceres/sleeplog/test/events.log'
fi
A shell 'systemctl enable --now sleeplogd && sleep 3 && systemctl is-active sleeplogd && cat /home/ceres/sleeplog/status.txt && tail -n 3 /home/ceres/sleeplog/events.log'
