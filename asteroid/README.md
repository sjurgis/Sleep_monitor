# asteroid-sleep-monitor

Automatic sleep breathing / apnea-screening logger for **AsteroidOS** smartwatches (developed on the OPPO Watch 46mm, `beluga`),
derived from [midibody/Sleep_monitor](https://github.com/midibody/Sleep_monitor) (AGPL-3.0). The upstream Arduino firmware is kept
unchanged at the repo root; everything AsteroidOS-specific lives in `asteroid/`.

**Not a medical device.** Output is a screening estimate for personal experimentation.

## How it works

* `sleeplogd --auto` (systemd system service, root) runs on the watch:
  * **on charger**: nothing runs (one alarm tick per minute only checks the charger).
  * **worn / off charger (IDLE)**: every 60 s a `CLOCK_BOOTTIME_ALARM` timer wakes the watch, it samples the accelerometer for 5 s
    (+ the co-processor step counter), then lets the watch suspend again.
  * **sleep onset**: 15 consecutive minutes of still probes (25 min between 09:00 and 21:00, so naps still count) and not a
    "lying face-up on a table" noise-floor signal -> **LOGGING**: wakelock held, accelerometer (~26 Hz, hardware max via sensorfw)
    + gyroscope (~50 Hz) written to `/home/ceres/sleeplog/sleep-YYYYmmdd-HHMMSS.slg`. The preceding probe snippets are
    stored at the start as pre-roll.
  * **session end**: put on charger, or >= 10 "active" minutes within 15 minutes (minute is active if >= 3 of its 5 s windows have
    |a| std > 0.25 m/s², or >= 12 steps), or 16 h.
  * Retention: newest 40 sessions and <= 1.5 GB. A session interrupted by a crash/reboot is recovered on next start.
  * Progress: `/home/ceres/sleeplog/status.txt`, `/home/ceres/sleeplog/events.log` (every probe with std/steps/tilt/battery).
* Mac side (`asteroid/mac/install-mac.sh`): launchd job every 15 min pulls finished sessions over SSH into `~/SleepLogs` and runs
  `analyze.py` (plot PNG + JSON + summary, macOS notification).
* `analyze.py`: primary method is the wrist-IMU respiratory event index of
  [Hayano et al., Sci Rep 2024](https://pmc.ncbi.nlm.nih.gov/articles/PMC10876631/) (0.13–0.70 Hz band-pass per axis, vector norm,
  rectified upper envelope, 3 s vs 30 s trend, drops > 35 % lasting 10–90 s, separately for accel and gyro), plus breathing rate per
  still 60 s epoch, per-minute activity / sleep-wake, wrist orientation, and a port of Sleep_monitor's breath detector.

## Tuning / disabling

* Thresholds: `/etc/sleeplogd.conf` (all keys documented there), then `systemctl restart sleeplogd`.
* Disable on the watch: `systemctl disable --now sleeplogd`. Re-enable: `systemctl enable --now sleeplogd`.
* Disable on the Mac: `launchctl bootout gui/$(id -u)/com.asteroid.sleeplog-sync`.
* Manual recording: `sleeplogd -o /home/ceres/sleeplog/test.slg -d 120 --wakelock`.

## Build

AsteroidOS Qt6 SDK (`oecore-meta-toolchain-qt6-x86_64-armv7vehf-neon-*.sh` from release.asteroidos.org/nightlies/sdk):

```
. /path/to/sdk/environment-setup-armv7vehf-neon-oe-linux-gnueabi
cmake -S asteroid -B build && cmake --build build && $STRIP build/sleeplogd
```

Install on the watch (root adb): push `build/sleeplogd` to `/usr/bin/`, `asteroid/systemd/sleeplogd.service` to
`/etc/systemd/system/`, `asteroid/systemd/sleeplogd.conf` to `/etc/`, then `systemctl daemon-reload && systemctl enable --now sleeplogd`.

## File format

See the header comment of `asteroid/logger/sleeplogd.cpp` (SLG v2: 64-byte header, 24-byte records).

## License

AGPL-3.0, same as upstream (see LICENSE). Hayano et al. method re-implemented from the paper's description.

## On-watch app "Sleep" (`asteroid/app`)

Pure-black, understated monitor. Shows the logger state from `status.txt` (Idle / Waiting for stillness / Recording since HH:MM,
elapsed time, battery), storage used, and the last session (start → end, duration, Hayano REI per hour, breathing rate).
The Mac sync builds `last_result.json` (`analysis/make_last_result.py`) and pushes it to `/home/ceres/sleeplog/last_result.json`.
Built as a plain Qt 6 Quick executable (QQuickView, like AsteroidApp) using `org.asteroid.controls` from the watch;
launcher entry `/usr/share/applications/asteroid-sleep.desktop`, icon `/usr/share/icons/asteroid/asteroid-sleep.svg` (dark grey moon).
`tools/install-watch.sh` installs the logger and the app in one run.

## Local web viewer (Mac)

    bash asteroid/web/install-web.sh

installs a launchd user agent (com.asteroid.sleeplog-web) that serves a dark, offline viewer for ~/SleepLogs at http://127.0.0.1:8766 (port 8765 is avoided because another local app uses it). See asteroid/web/README.md.
