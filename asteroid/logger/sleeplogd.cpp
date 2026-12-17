// sleeplogd - automatic sleep-session IMU logger for AsteroidOS (OPPO Watch / beluga)
// Part of asteroid-sleep-monitor (derived from midibody/Sleep_monitor, AGPL-3.0).
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Modes
//   sleeplogd --auto            daemon: low-duty motion probes while worn, full-rate logging during detected sleep
//   sleeplogd -o FILE -d SECS   manual fixed-length recording (bench tests)
//
// Auto mode state machine
//   CHARGING : on charger -> nothing runs except a 60 s alarm tick (no sensors, no wakelock)
//   IDLE     : off charger. Every probe_interval_s a CLOCK_BOOTTIME_ALARM timer wakes the SoC, we hold a
//              wakelock for probe_len_s, sample the accelerometer + step counter, release. Between probes the
//              watch suspends normally.
//   LOGGING  : entered when the last onset_min minutes of probes are all "still" (and not a table-like
//              noise-floor signal). Holds a wakelock, enters Night Mode (disables AOD, tilt-to-wake,
//              double-tap-to-wake, WiFi, BT, caps CPU to 1 core @ 800 MHz), logs accel+gyro at full rate,
//              writes the earlier probe snippets as pre-roll. Leaves on charger, sustained activity, or max
//              session length, restoring all Night Mode settings (also crash-safe restored on startup).
//
// File format (little endian), SLG v2:
//   header 64 B: "SLG1" | uint32 version=2 | int64 start_epoch_us | 48 B zero
//   record 24 B: uint8 type | uint8 flags | uint16 pad | float x,y,z | int64 t_us (CLOCK_REALTIME)
//     type 1 accel m/s^2, 2 gyro deg/s, 3 battery (x=%, y=current mA, z=accel samples last min),
//     type 4 marker (x: 1 start, 2 stop; y: reason code), 5 probe summary (x=motion std m/s^2, y=steps delta, z=tilt deg)
//     flags bit0 = pre-roll (sample came from an IDLE probe before sleep onset)

#include <QCoreApplication>
#include <QAccelerometer>
#include <QGyroscope>
#include <QStepCounterSensor>
#include <QSensor>
#include <QTimer>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QDateTime>
#include <QSocketNotifier>
#include <QElapsedTimer>
#include <QProcess>
#include <QMap>
#include <deque>
#include <vector>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <csignal>
#include <unistd.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <time.h>

#pragma pack(push, 1)
struct Rec { uint8_t type; uint8_t flags; uint16_t pad; float x, y, z; int64_t t_us; };
#pragma pack(pop)
static_assert(sizeof(Rec) == 24, "record size");

static int sigFd[2];
static void onSignal(int) { char a = 1; (void)!::write(sigFd[0], &a, 1); }
static int64_t nowUs() { timespec ts; clock_gettime(CLOCK_REALTIME, &ts); return int64_t(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000; }
static QString readSys(const QString &p) { QFile f(p); if (!f.open(QIODevice::ReadOnly)) return {}; return QString::fromLatin1(f.readAll()).trimmed(); }
static bool writeSys(const char *p, const char *v) { QFile f(p); if (!f.open(QIODevice::WriteOnly)) return false; return f.write(v) > 0; }
static bool writeSysQ(const QString &p, const QString &v) { QFile f(p); if (!f.open(QIODevice::WriteOnly)) return false; return f.write(v.toLatin1()) > 0; }
static QString runCmd(const QString &prog, const QStringList &args, int timeoutMs = 8000) {
    QProcess p; p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(prog, args);
    if (!p.waitForFinished(timeoutMs)) { p.kill(); p.waitForFinished(1000); }
    return QString::fromUtf8(p.readAllStandardOutput());
}
static QByteArray pickBackend(const QByteArray &type) {
    const auto ids = QSensor::sensorsForType(type);
    for (const auto &id : ids) if (id.contains("sensorfw")) return id;
    return ids.isEmpty() ? QByteArray() : ids.first();
}
static bool onCharger() {
    const QString st = readSys("/sys/class/power_supply/battery/status");
    if (st == "Charging" || st == "Full") return true;
    QDir d("/sys/class/power_supply");
    for (const QString &n : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString type = readSys(d.filePath(n) + "/type");
        if ((type == "USB" || type == "Mains" || type == "Wireless" || type.startsWith("USB_")) && readSys(d.filePath(n) + "/online") == "1") return true;
    }
    return false;
}

struct Cfg {
    QString dir = "/home/ceres/sleeplog";
    int rate = 25;                 // requested full-rate Hz (accel+gyro)
    bool gyro = true;              // log gyroscope alongside accelerometer
    int probeIntervalS = 60;       // IDLE probe period
    int probeLenS = 5;             // IDLE probe length
    int onsetMinNight = 15;        // minutes of stillness to start logging, 21:00-09:00
    int onsetMinDay = 25;          // same during the day (soft time-of-day prior; naps still work)
    double stillStd = 0.06;        // m/s^2: probe std of |a| below this = still
    int stillSteps = 3;            // steps since previous probe allowed for "still"
    double tableStd = 0.012;       // m/s^2: whole window below this AND face-up = lying on a table, not worn
    double tableTiltDeg = 6;       // face-up tolerance for the table rule
    double wakeStd = 0.25;         // m/s^2: 5 s window std above this = movement
    int wakeWindows = 3;           // >= this many moving 5 s windows in a minute = active minute
    int wakeSteps = 12;            // steps in a minute = active minute
    int stopActiveMin = 10;        // active minutes within stopWindowMin -> end session
    int stopWindowMin = 15;
    int maxSessionH = 16;
    int keepFiles = 40;            // retention: newest N session files ...
    qint64 maxDirMB = 1500;        // ... and total size cap
    bool nightMode = true;         // disable AOD + tilt/doubletap wake during LOGGING
    bool nightWifiOff = true;      // disable WiFi during LOGGING (~43 mA saved)
    bool nightBtOff = true;        // disable Bluetooth during LOGGING (~11 mA saved)
    bool nightCpuLow = true;       // cap CPU to 800 MHz + offline cpu1 during LOGGING
    bool ignoreCharger = false;    // testing only
};
static void loadCfg(Cfg &c, const QString &path) {
    QFile f(path); if (!f.open(QIODevice::ReadOnly)) return;
    for (QByteArray line : f.readAll().split('\n')) {
        int hash = line.indexOf('#'); if (hash >= 0) line = line.left(hash);
        line = line.trimmed(); if (line.isEmpty()) continue;
        int eq = line.indexOf('='); if (eq < 0) continue;
        QByteArray k = line.left(eq).trimmed(), v = line.mid(eq + 1).trimmed();
        if (k == "dir") c.dir = QString::fromUtf8(v);
        else if (k == "rate") c.rate = v.toInt();
        else if (k == "gyro") c.gyro = v.toInt() != 0;
        else if (k == "probe_interval_s") c.probeIntervalS = v.toInt();
        else if (k == "probe_len_s") c.probeLenS = v.toInt();
        else if (k == "onset_min_night") c.onsetMinNight = v.toInt();
        else if (k == "onset_min_day") c.onsetMinDay = v.toInt();
        else if (k == "still_std") c.stillStd = v.toDouble();
        else if (k == "still_steps") c.stillSteps = v.toInt();
        else if (k == "table_std") c.tableStd = v.toDouble();
        else if (k == "table_tilt_deg") c.tableTiltDeg = v.toDouble();
        else if (k == "wake_std") c.wakeStd = v.toDouble();
        else if (k == "wake_windows") c.wakeWindows = v.toInt();
        else if (k == "wake_steps") c.wakeSteps = v.toInt();
        else if (k == "stop_active_min") c.stopActiveMin = v.toInt();
        else if (k == "stop_window_min") c.stopWindowMin = v.toInt();
        else if (k == "max_session_h") c.maxSessionH = v.toInt();
        else if (k == "keep_files") c.keepFiles = v.toInt();
        else if (k == "max_dir_mb") c.maxDirMB = v.toLongLong();
        else if (k == "night_mode") c.nightMode = v.toInt() != 0;
        else if (k == "night_wifi_off") c.nightWifiOff = v.toInt() != 0;
        else if (k == "night_bt_off") c.nightBtOff = v.toInt() != 0;
        else if (k == "night_cpu_low") c.nightCpuLow = v.toInt() != 0;
        else if (k == "ignore_charger") c.ignoreCharger = v.toInt() != 0;
    }
}

struct Sample { int64_t t; float x, y, z; };
struct Probe { int64_t t; double std; int steps; double tilt; std::vector<Sample> s; };

static double magStd(const std::vector<Sample> &v, size_t from = 0, size_t to = SIZE_MAX) {
    to = std::min(to, v.size()); if (to <= from + 2) return -1;
    double s = 0, s2 = 0; size_t n = 0;
    for (size_t i = from; i < to; ++i) { double m = std::sqrt(double(v[i].x) * v[i].x + double(v[i].y) * v[i].y + double(v[i].z) * v[i].z); s += m; s2 += m * m; ++n; }
    double mu = s / n; return std::sqrt(std::max(0.0, s2 / n - mu * mu));
}
static double tiltFromFaceUp(const std::vector<Sample> &v) {
    if (v.empty()) return 180;
    double x = 0, y = 0, z = 0; for (auto &s : v) { x += s.x; y += s.y; z += s.z; }
    double n = std::sqrt(x * x + y * y + z * z); if (n <= 0) return 180;
    return std::acos(std::max(-1.0, std::min(1.0, z / n))) * 180 / M_PI;
}

class Daemon : public QObject {
public:
    Cfg c; QFile events; QFile out; QByteArray buf; QString partPath;
    QAccelerometer acc; QGyroscope gyr; QStepCounterSensor stepS;
    enum State { CHARGING, IDLE, PROBING, LOGGING } st = IDLE;
    std::deque<Probe> hist; std::vector<Sample> cur; int lastSteps = -1;
    int tfd = -1; QSocketNotifier *tn = nullptr; bool alarmClock = true;
    // logging-mode bookkeeping
    std::vector<Sample> minuteAcc; std::deque<int> activeHist; int minuteStepsStart = -1;
    int64_t sessionStart = 0; quint64 nAccMin = 0; bool manual = false;

    void ev(const QString &s) {
        QByteArray l = (QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss ") + s + "\n").toUtf8();
        events.write(l); events.flush(); fputs(l.constData(), stderr);
    }
    void put(uint8_t t, double x, double y, double z, int64_t ts = 0, uint8_t fl = 0) {
        Rec r{t, fl, 0, float(x), float(y), float(z), ts ? ts : nowUs()}; buf.append(reinterpret_cast<const char *>(&r), sizeof r);
    }
    void battRec() { put(3, readSys("/sys/class/power_supply/battery/capacity").toInt(), readSys("/sys/class/power_supply/battery/current_now").toLongLong() / 1000.0, double(nAccMin)); nAccMin = 0; }
    int steps() { auto *r = stepS.reading(); return r ? r->steps() : -1; }
    QString batt() { return readSys("/sys/class/power_supply/battery/capacity") + "% " + QString::number(readSys("/sys/class/power_supply/battery/current_now").toLongLong() / 1000.0, 'f', 1) + "mA"; }
    void status() {
        QFile f(c.dir + "/status.txt"); if (!f.open(QIODevice::WriteOnly)) return;
        const char *names[] = {"charging", "idle", "probing", "logging"};
        QString s = QString("state=%1\nupdated=%2\nprobes_in_history=%3\nbattery=%4\nsession=%5\n").arg(names[st]).arg(QDateTime::currentDateTime().toString(Qt::ISODate)).arg(hist.size()).arg(batt()).arg(st == LOGGING ? partPath : QString());
        f.write(s.toUtf8());
    }

    QString nightStatePath() const { return c.dir + "/.night_state"; }

    static QString parseMceField(const QString &mceOut, const QString &prefix, const QString &fallback) {
        for (const QString &line : mceOut.split('\n')) {
            if (line.trimmed().startsWith(prefix)) {
                int col = line.indexOf(':');
                if (col >= 0) {
                    QString val = line.mid(col + 1).trimmed().section(' ', 0, 0);
                    if (!val.isEmpty()) return val;
                }
            }
        }
        return fallback;
    }

    static int parseConnmanPowered(const QString &techOut, const QString &techPath, int fallback) {
        bool inSec = false;
        for (const QString &raw : techOut.split('\n')) {
            QString l = raw.trimmed();
            if (l.startsWith("/net/connman/technology/")) { inSec = (l == techPath); continue; }
            if (inSec && l.startsWith("Powered = ")) return l.endsWith("True") ? 1 : 0;
        }
        return fallback;
    }

    void enterNightMode() {
        if (!c.nightMode) return;
        const QString sp = nightStatePath();
        if (QFile::exists(sp)) return; // already in night mode; keep original saved values

        const QString mceOut = runCmd("/usr/sbin/mcetool", {});
        const QString lpm = parseMceField(mceOut, "Use low power mode:", "enabled");
        const QString wrist = parseMceField(mceOut, "Wrist tilt gesture detection:", "enabled");
        const QString dt = parseMceField(mceOut, "Double-tap wakeup policy:", "proximity");

        const QString techOut = runCmd("/usr/bin/connmanctl", {"technologies"});
        const int wifi = parseConnmanPowered(techOut, "/net/connman/technology/wifi", 1);
        const int bt = parseConnmanPowered(techOut, "/net/connman/technology/bluetooth", 1);

        QString cpu1 = readSys("/sys/devices/system/cpu/cpu1/online");
        if (cpu1.isEmpty()) cpu1 = "1";
        QString maxFreq = readSys("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq");
        if (maxFreq.isEmpty()) maxFreq = "1094400";

        // Persist saved state atomically before modifying anything
        const QString tmp = sp + ".tmp";
        QFile f(tmp);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QString body = QString("lpm=%1\nwrist=%2\ndoubletap=%3\nwifi=%4\nbt=%5\ncpu1=%6\nmax_freq=%7\n")
                               .arg(lpm, wrist, dt).arg(wifi).arg(bt).arg(cpu1, maxFreq);
            f.write(body.toUtf8());
            f.flush();
            fsync(f.handle());
            f.close();
            QFile::rename(tmp, sp);
        }

        runCmd("/usr/sbin/mcetool", {"--set-low-power-mode=disabled"});
        runCmd("/usr/sbin/mcetool", {"--set-wrist-gesture-detection=disabled"});
        runCmd("/usr/sbin/mcetool", {"--set-doubletap-wakeup=never"});
        if (c.nightWifiOff && wifi) runCmd("/usr/bin/connmanctl", {"disable", "wifi"});
        if (c.nightBtOff && bt) runCmd("/usr/bin/connmanctl", {"disable", "bluetooth"});
        if (c.nightCpuLow) {
            const QString minFreq = readSys("/sys/devices/system/cpu/cpu0/cpufreq/scaling_min_freq");
            if (!minFreq.isEmpty()) writeSysQ("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq", minFreq);
            writeSys("/sys/devices/system/cpu/cpu1/online", "0");
        }
        ev(QString("night mode ON (saved lpm=%1 wrist=%2 dt=%3 wifi=%4 bt=%5 cpu1=%6 maxf=%7)")
               .arg(lpm, wrist, dt).arg(wifi).arg(bt).arg(cpu1, maxFreq));
    }

    void leaveNightMode(const QString &reason = QString()) {
        const QString sp = nightStatePath();
        if (!QFile::exists(sp)) return;

        QMap<QString, QString> m;
        QFile f(sp);
        if (f.open(QIODevice::ReadOnly)) {
            for (const QByteArray &l : f.readAll().split('\n')) {
                int eq = l.indexOf('=');
                if (eq > 0) m[QString::fromUtf8(l.left(eq)).trimmed()] = QString::fromUtf8(l.mid(eq + 1)).trimmed();
            }
            f.close();
        }

        const QString maxFreq = m.value("max_freq", "1094400");
        const QString cpu1 = m.value("cpu1", "1");
        const QString lpm = m.value("lpm", "enabled");
        const QString wrist = m.value("wrist", "enabled");
        const QString dt = m.value("doubletap", "proximity");
        const int wifi = m.value("wifi", "1").toInt();
        const int bt = m.value("bt", "1").toInt();

        // Restore CPU first so subsequent calls run at full speed
        writeSysQ("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq", maxFreq);
        writeSysQ("/sys/devices/system/cpu/cpu1/online", cpu1);

        runCmd("/usr/sbin/mcetool", {"--set-low-power-mode=" + lpm});
        runCmd("/usr/sbin/mcetool", {"--set-wrist-gesture-detection=" + wrist});
        runCmd("/usr/sbin/mcetool", {"--set-doubletap-wakeup=" + dt});

        if (wifi) {
            runCmd("/usr/bin/connmanctl", {"enable", "wifi"});
            // Restart adbd if active so TCP ADB doesn't stay stuck offline after wlan0 bounce
            runCmd("/bin/systemctl", {"--no-block", "try-restart", "android-tools-adbd.service"}, 3000);
        }
        if (bt) runCmd("/usr/bin/connmanctl", {"enable", "bluetooth"});

        QFile::remove(sp);
        ev(QString("night mode OFF%1 (restored lpm=%2 wrist=%3 dt=%4 wifi=%5 bt=%6 cpu1=%7 maxf=%8)")
               .arg(reason.isEmpty() ? QString() : " [" + reason + "]", lpm, wrist, dt).arg(wifi).arg(bt).arg(cpu1, maxFreq));
    }

    void setup() {
        acc.setIdentifier(pickBackend(QAccelerometer::sensorType)); acc.setAlwaysOn(true); acc.setSkipDuplicates(false);
        gyr.setIdentifier(pickBackend(QGyroscope::sensorType)); gyr.setAlwaysOn(true); gyr.setSkipDuplicates(false);
        stepS.setIdentifier(pickBackend(QStepCounterSensor::sensorType)); stepS.setAlwaysOn(true);
        connect(&acc, &QSensor::readingChanged, this, [this] {
            auto *r = acc.reading(); int64_t t = nowUs();
            if (st == PROBING) cur.push_back({t, float(r->x()), float(r->y()), float(r->z())});
            else if (st == LOGGING || manual) { put(1, r->x(), r->y(), r->z(), t); ++nAccMin; if (!manual) minuteAcc.push_back({t, float(r->x()), float(r->y()), float(r->z())}); }
        });
        connect(&gyr, &QSensor::readingChanged, this, [this] { auto *r = gyr.reading(); if (st == LOGGING || manual) put(2, r->x(), r->y(), r->z()); });
    }
    void startTicks() {
        tfd = timerfd_create(CLOCK_BOOTTIME_ALARM, TFD_NONBLOCK | TFD_CLOEXEC);
        if (tfd < 0) { alarmClock = false; tfd = timerfd_create(CLOCK_BOOTTIME, TFD_NONBLOCK | TFD_CLOEXEC); ev("warning: CLOCK_BOOTTIME_ALARM unavailable, probes will not wake the watch from suspend"); }
        itimerspec its{}; its.it_value.tv_sec = 5; its.it_interval.tv_sec = c.probeIntervalS; timerfd_settime(tfd, 0, &its, nullptr);
        tn = new QSocketNotifier(tfd, QSocketNotifier::Read, this);
        connect(tn, &QSocketNotifier::activated, this, [this] { uint64_t n; (void)!::read(tfd, &n, sizeof n); tick(); });
    }
    void tick() {
        bool chg = !c.ignoreCharger && onCharger();
        if (st == LOGGING) { minuteEval(chg); status(); return; }
        if (chg) { if (st != CHARGING) { ev("on charger -> idle monitor paused"); hist.clear(); } st = CHARGING; status(); return; }
        if (st == CHARGING) ev("off charger -> idle monitor running (" + batt() + ")");
        if (st == PROBING) return;
        // probe
        writeSys("/sys/power/wake_lock", "sleeplogd_probe");
        st = PROBING; cur.clear();
        if (!stepS.isActive()) stepS.start();
        acc.setDataRate(10); acc.start();
        QTimer::singleShot(c.probeLenS * 1000, this, [this] { endProbe(); });
    }
    void endProbe() {
        acc.stop();
        int s = steps(); int dsteps = (s >= 0 && lastSteps >= 0) ? std::max(0, s - lastSteps) : -1; if (s >= 0) lastSteps = s;
        Probe p{nowUs(), magStd(cur), dsteps, tiltFromFaceUp(cur), cur};
        // drop history if probes were missed (watch did not wake) - stillness must be continuous
        if (!hist.empty() && p.t - hist.back().t > int64_t(c.probeIntervalS) * 3 * 1000000) { ev(QString("probe gap %1 s -> history reset").arg((p.t - hist.back().t) / 1000000)); hist.clear(); }
        hist.push_back(std::move(p));
        size_t keep = size_t(std::max(c.onsetMinNight, c.onsetMinDay) * 60 / c.probeIntervalS + 2);
        while (hist.size() > keep) hist.pop_front();
        const Probe &b = hist.back();
        ev(QString("probe n=%1 std=%2 steps=%3 tilt=%4 batt=%5").arg(b.s.size()).arg(b.std, 0, 'f', 4).arg(b.steps).arg(b.tilt, 0, 'f', 1).arg(batt()));
        st = IDLE;
        if (onsetReached()) startSession(); else writeSys("/sys/power/wake_unlock", "sleeplogd_probe");
        status();
    }
    bool onsetReached() {
        int h = QTime::currentTime().hour();
        int need = (h >= 21 || h < 9) ? c.onsetMinNight : c.onsetMinDay;
        size_t n = size_t(need * 60 / c.probeIntervalS); if (n < 1 || hist.size() < n) return false;
        bool tableLike = true;
        for (size_t i = hist.size() - n; i < hist.size(); ++i) {
            const Probe &p = hist[i];
            if (p.std < 0 || p.std > c.stillStd) return false;
            if (p.steps > c.stillSteps) return false;
            if (!(p.std < c.tableStd && p.tilt < c.tableTiltDeg)) tableLike = false;
        }
        if (tableLike) { ev("still but table-like (face-up, noise floor) -> not starting"); return false; }
        return true;
    }
    void openFile(const QString &path) {
        out.setFileName(path); out.open(QIODevice::WriteOnly);
        char hdr[64] = {0}; memcpy(hdr, "SLG1", 4); uint32_t ver = 2; memcpy(hdr + 4, &ver, 4); int64_t s0 = nowUs(); memcpy(hdr + 8, &s0, 8); out.write(hdr, 64);
    }
    void startSession() {
        writeSys("/sys/power/wake_lock", "sleeplogd");
        writeSys("/sys/power/wake_unlock", "sleeplogd_probe");
        enterNightMode();
        QDir().mkpath(c.dir);
        partPath = c.dir + "/sleep-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss") + ".slg.part";
        openFile(partPath);
        for (auto &p : hist) { for (auto &s : p.s) put(1, s.x, s.y, s.z, s.t, 1); put(5, p.std, p.steps, p.tilt, p.t, 1); }
        put(4, 1, 0, 0); battRec();
        sessionStart = nowUs(); activeHist.clear(); minuteAcc.clear(); minuteStepsStart = steps();
        acc.setDataRate(c.rate); acc.start();
        if (c.gyro) { gyr.setDataRate(c.rate); gyr.start(); }
        st = LOGGING; ev("sleep onset -> logging " + partPath + " (" + batt() + ")");
        flushTimer.start();
    }
    QTimer flushTimer;
    void minuteEval(bool chg) {
        // classify the last minute
        int moving = 0; size_t win = size_t(std::max(1, c.rate / 2) * 5); // approx samples per 5 s; refined below
        if (minuteAcc.size() > 4) {
            double secs = (minuteAcc.back().t - minuteAcc.front().t) / 1e6; double fs = secs > 0 ? minuteAcc.size() / secs : c.rate;
            win = std::max<size_t>(5, size_t(fs * 5));
            for (size_t i = 0; i + win <= minuteAcc.size(); i += win) if (magStd(minuteAcc, i, i + win) > c.wakeStd) ++moving;
        }
        int s = steps(); int ds = (s >= 0 && minuteStepsStart >= 0) ? s - minuteStepsStart : 0; minuteStepsStart = s;
        bool active = moving >= c.wakeWindows || ds >= c.wakeSteps;
        activeHist.push_back(active ? 1 : 0); while (int(activeHist.size()) > c.stopWindowMin) activeHist.pop_front();
        int nAct = 0; for (int a : activeHist) nAct += a;
        put(5, minuteAcc.size() > 4 ? magStd(minuteAcc) : -1, ds, moving);
        battRec(); minuteAcc.clear();
        int reason = 0;
        if (chg) reason = 1; else if (nAct >= c.stopActiveMin) reason = 2; else if (nowUs() - sessionStart > int64_t(c.maxSessionH) * 3600 * 1000000) reason = 3;
        if (reason) stopSession(reason);
    }
    void stopSession(int reason) {
        acc.stop(); gyr.stop(); flushTimer.stop();
        put(4, 2, reason, 0); out.write(buf); buf.clear(); out.close();
        QString fin = partPath.left(partPath.size() - 5);
        QFile::rename(partPath, fin);
        if (passwd *pw = getpwnam("ceres")) { chown(QFile::encodeName(fin).constData(), pw->pw_uid, pw->pw_gid); }
        const char *why[] = {"", "charger", "sustained activity", "max length", "daemon stopped"};
        const char *w = (reason >= 0 && reason <= 4) ? why[reason] : "unknown";
        ev(QString("session end (%1) -> %2, %3 MB (%4)").arg(w).arg(fin).arg(QFileInfo(fin).size() / 1048576.0, 0, 'f', 1).arg(batt()));
        leaveNightMode(w);
        hist.clear(); st = (!c.ignoreCharger && onCharger()) ? CHARGING : IDLE;
        writeSys("/sys/power/wake_unlock", "sleeplogd");
        retention();
    }
    void retention() {
        QDir d(c.dir); auto files = d.entryInfoList({"sleep-*.slg", "sleep-*.slg.done"}, QDir::Files, QDir::Time | QDir::Reversed); // oldest first
        qint64 total = 0; for (auto &f : files) total += f.size();
        int count = files.size();
        for (auto &f : files) {
            if (count <= c.keepFiles && total <= c.maxDirMB * 1048576) break;
            total -= f.size(); --count; QFile::remove(f.absoluteFilePath()); ev("retention: removed " + f.fileName());
        }
    }
    void shutdown() {
        if (st == LOGGING) stopSession(4);
        else {
            if (st == PROBING) { acc.stop(); writeSys("/sys/power/wake_unlock", "sleeplogd_probe"); }
            leaveNightMode("shutdown");
        }
        ev("daemon stopped");
    }
};

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    Daemon d; d.setup();
    QString outPath; int durationS = 0; bool autoMode = false, wakelock = false, gyro = true;
    bool nightOnCmd = false, nightOffCmd = false;
    QString cfgPath = "/etc/sleeplogd.conf";
    const QStringList a = app.arguments();
    for (int i = 1; i < a.size(); ++i) {
        if (a[i] == "--auto") autoMode = true;
        else if (a[i] == "-c" && i + 1 < a.size()) cfgPath = a[++i];
        else if (a[i] == "-o" && i + 1 < a.size()) outPath = a[++i];
        else if (a[i] == "-r" && i + 1 < a.size()) d.c.rate = a[++i].toInt();
        else if (a[i] == "-d" && i + 1 < a.size()) durationS = a[++i].toInt();
        else if (a[i] == "--wakelock") wakelock = true;
        else if (a[i] == "--no-gyro") gyro = false;
        else if (a[i] == "--night-on") nightOnCmd = true;
        else if (a[i] == "--night-off") nightOffCmd = true;
        else { fprintf(stderr, "usage: sleeplogd --auto [-c conf] | -o file -d secs [-r hz] [--wakelock] [--no-gyro] | --night-on | --night-off\n"); return 2; }
    }
    if (nightOnCmd || nightOffCmd) {
        loadCfg(d.c, cfgPath); QDir().mkpath(d.c.dir);
        d.events.setFileName(d.c.dir + "/events.log"); d.events.open(QIODevice::Append);
        if (nightOnCmd) d.enterNightMode(); else d.leaveNightMode("manual");
        return 0;
    }
    socketpair(AF_UNIX, SOCK_STREAM, 0, sigFd);
    QSocketNotifier sn(sigFd[1], QSocketNotifier::Read);
    signal(SIGTERM, onSignal); signal(SIGINT, onSignal);
    QObject::connect(&d.flushTimer, &QTimer::timeout, [&] { if (!d.buf.isEmpty()) { d.out.write(d.buf); d.out.flush(); d.buf.clear(); } });
    d.flushTimer.setInterval(5000);

    if (autoMode) {
        loadCfg(d.c, cfgPath); QDir().mkpath(d.c.dir);
        if (passwd *pw = getpwnam("ceres")) chown(QFile::encodeName(d.c.dir).constData(), pw->pw_uid, pw->pw_gid);
        d.events.setFileName(d.c.dir + "/events.log"); d.events.open(QIODevice::Append);
        // crash-safe restore if previous run died in Night Mode
        d.leaveNightMode("startup recovery");
        // recover a session interrupted by crash/reboot
        for (auto &f : QDir(d.c.dir).entryInfoList({"*.slg.part"}, QDir::Files)) { QString fin = f.absoluteFilePath().chopped(5); QFile::rename(f.absoluteFilePath(), fin); d.ev("recovered interrupted session " + fin); }
        d.ev(QString("daemon start: probe %1s/%2s, onset %3/%4 min, still_std %5, wake_std %6, stop %7/%8 min, rate %9, gyro %10, night %11")
             .arg(d.c.probeIntervalS).arg(d.c.probeLenS).arg(d.c.onsetMinNight).arg(d.c.onsetMinDay).arg(d.c.stillStd).arg(d.c.wakeStd).arg(d.c.stopActiveMin).arg(d.c.stopWindowMin).arg(d.c.rate).arg(d.c.gyro ? 1 : 0).arg(d.c.nightMode ? 1 : 0));
        d.st = (!d.c.ignoreCharger && onCharger()) ? Daemon::CHARGING : Daemon::IDLE;
        d.startTicks(); d.status();
        QObject::connect(&sn, &QSocketNotifier::activated, [&] { char ch; (void)!::read(sigFd[1], &ch, 1); d.shutdown(); app.quit(); });
        return app.exec();
    }
    // manual mode
    if (outPath.isEmpty()) outPath = QStringLiteral("/home/ceres/sleeplog/manual-%1.slg").arg(QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss"));
    d.manual = true; d.openFile(outPath); d.put(4, 1, d.c.rate, wakelock);
    if (wakelock) writeSys("/sys/power/wake_lock", "sleeplogd_manual");
    quint64 nA = 0, nG = 0;
    QObject::connect(&d.acc, &QSensor::readingChanged, [&] { ++nA; });
    QObject::connect(&d.gyr, &QSensor::readingChanged, [&] { ++nG; });
    d.acc.setDataRate(d.c.rate); d.acc.start(); if (gyro) { d.gyr.setDataRate(d.c.rate); d.gyr.start(); }
    for (auto &rr : d.acc.availableDataRates()) fprintf(stderr, "acc rate range %g-%g\n", rr.first, rr.second);
    for (auto &rr : d.gyr.availableDataRates()) fprintf(stderr, "gyro rate range %g-%g\n", rr.first, rr.second);
    d.battRec(); d.flushTimer.start();
    QTimer bt; bt.setInterval(60000); QObject::connect(&bt, &QTimer::timeout, [&] { d.battRec(); }); bt.start();
    auto finish = [&] {
        d.flushTimer.stop(); bt.stop(); d.acc.stop(); d.gyr.stop(); d.battRec(); d.put(4, 2, 0, 0); d.out.write(d.buf); d.buf.clear(); d.out.close();
        if (wakelock) writeSys("/sys/power/wake_unlock", "sleeplogd_manual");
        fprintf(stderr, "sleeplogd: %llu acc, %llu gyro samples\n", (unsigned long long)nA, (unsigned long long)nG); app.quit();
    };
    if (durationS > 0) QTimer::singleShot(durationS * 1000, finish);
    QObject::connect(&sn, &QSocketNotifier::activated, [&] { char ch; (void)!::read(sigFd[1], &ch, 1); finish(); });
    return app.exec();
}
