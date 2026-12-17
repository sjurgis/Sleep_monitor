// asteroid-sleep - "Sleep" app for AsteroidOS: monitors the sleeplogd automatic sleep logger.
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Reads (all under /home/ceres/sleeplog):
//   status.txt         written by sleeplogd --auto (state=charging|idle|probing|logging, session=<file>.part, ...)
//   sleep-*.slg        finished sessions
//   last_result.json   pushed back by the Mac sync after analysis (Hayano REI etc.)
// Provides plain data + strings; the UI is main.qml.

#include <QGuiApplication>
#include <QQuickView>
#include <QQmlEngine>
#include <QQmlContext>
#include <QScreen>
#include <QObject>
#include <QTimer>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>

class SleepMonitor : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString state READ state NOTIFY changed)
    Q_PROPERTY(QString stateLabel READ stateLabel NOTIFY changed)
    Q_PROPERTY(QString stateDetail READ stateDetail NOTIFY changed)
    Q_PROPERTY(bool recording READ recording NOTIFY changed)
    Q_PROPERTY(QString storageText READ storageText NOTIFY changed)
    Q_PROPERTY(bool daemonRunning READ daemonRunning NOTIFY changed)
    Q_PROPERTY(bool haveLast READ haveLast NOTIFY changed)
    Q_PROPERTY(QString lastTitle READ lastTitle NOTIFY changed)
    Q_PROPERTY(QString lastRange READ lastRange NOTIFY changed)
    Q_PROPERTY(QString lastDuration READ lastDuration NOTIFY changed)
    Q_PROPERTY(QString lastRei READ lastRei NOTIFY changed)
    Q_PROPERTY(QString lastReiDetail READ lastReiDetail NOTIFY changed)
    Q_PROPERTY(QString lastBreathing READ lastBreathing NOTIFY changed)
    Q_PROPERTY(QString lastNote READ lastNote NOTIFY changed)
public:
    explicit SleepMonitor(QObject *p = nullptr) : QObject(p) {
        m_dir = QString::fromLocal8Bit(qgetenv("SLEEPLOG_DIR"));
        if (m_dir.isEmpty()) m_dir = QStringLiteral("/home/ceres/sleeplog");
        connect(&m_timer, &QTimer::timeout, this, &SleepMonitor::refresh);
        m_timer.start(5000);
        refresh();
    }

    QString state() const { return m_state; }
    QString stateLabel() const { return m_stateLabel; }
    QString stateDetail() const { return m_stateDetail; }
    bool recording() const { return m_recording; }
    QString storageText() const { return m_storage; }
    bool daemonRunning() const { return m_daemon; }
    bool haveLast() const { return m_haveLast; }
    QString lastTitle() const { return m_lastTitle; }
    QString lastRange() const { return m_lastRange; }
    QString lastDuration() const { return m_lastDuration; }
    QString lastRei() const { return m_lastRei; }
    QString lastReiDetail() const { return m_lastReiDetail; }
    QString lastBreathing() const { return m_lastBreathing; }
    QString lastNote() const { return m_lastNote; }

    Q_INVOKABLE void refresh() {
        QMap<QString, QString> st;
        QFile f(m_dir + "/status.txt");
        QDateTime updated;
        if (f.open(QIODevice::ReadOnly)) {
            for (const QByteArray &l : f.readAll().split('\n')) {
                int eq = l.indexOf('='); if (eq > 0) st[QString::fromUtf8(l.left(eq)).trimmed()] = QString::fromUtf8(l.mid(eq + 1)).trimmed();
            }
            updated = QFileInfo(f).lastModified();
        }
        qint64 age = updated.secsTo(QDateTime::currentDateTime());
        m_daemon = QFile::exists(m_dir + "/status.txt") && updated.isValid() && age > -120 && age < 180;
        const QString s = st.value("state");
        m_recording = false;
        int probes = st.value("probes_in_history").toInt();
        if (!QFile::exists(m_dir + "/status.txt")) { m_state = "none"; m_stateLabel = "Logger not installed"; m_stateDetail = "status.txt missing"; }
        else if (!m_daemon && s != "logging") { m_state = "stopped"; m_stateLabel = "Logger not running"; m_stateDetail = "last update " + updated.toString("ddd HH:mm"); }
        else if (s == "charging") { m_state = s; m_stateLabel = "Idle"; m_stateDetail = "on charger"; }
        else if (s == "idle" || s == "probing") {
            m_state = s; m_stateLabel = "Waiting for stillness";
            m_stateDetail = probes > 0 ? QString("%1 still probe%2 so far").arg(probes).arg(probes == 1 ? "" : "s") : QString("off charger, monitoring motion");
        } else if (s == "logging") {
            m_recording = true; m_state = s;
            QDateTime start = sessionStart(st.value("session"));
            m_stateLabel = start.isValid() ? "Recording since " + start.toString("HH:mm") : "Recording";
            m_stateDetail = start.isValid() ? "for " + fmtDur(start.secsTo(QDateTime::currentDateTime())) : QString();
        } else { m_state = s; m_stateLabel = s.isEmpty() ? "Unknown" : s; m_stateDetail.clear(); }
        if (m_daemon && st.contains("battery")) m_stateDetail += (m_stateDetail.isEmpty() ? "" : "  ·  ") + st.value("battery").section(' ', 0, 0);

        // storage
        qint64 total = 0; int n = 0;
        for (const QFileInfo &fi : QDir(m_dir).entryInfoList(QDir::Files | QDir::NoDotAndDotDot)) {
            total += fi.size();
            if (fi.fileName().startsWith("sleep-") && fi.fileName().endsWith(".slg")) ++n;
        }
        m_storage = humanSize(total) + QString("  ·  %1 session%2").arg(n).arg(n == 1 ? "" : "s");

        readLast();
        emit changed();
    }

private:
    static QString humanSize(qint64 b) {
        if (b >= 1024LL * 1024 * 1024) return QString::number(b / 1073741824.0, 'f', 2) + " GB";
        if (b >= 1024 * 1024) return QString::number(b / 1048576.0, 'f', 1) + " MB";
        return QString::number(b / 1024.0, 'f', 0) + " KB";
    }
    static QString fmtDur(qint64 secs) {
        if (secs < 0) secs = 0;
        qint64 h = secs / 3600, m = (secs % 3600) / 60;
        return h > 0 ? QString("%1 h %2 min").arg(h).arg(m, 2, 10, QChar('0')) : QString("%1 min").arg(m);
    }
    static QDateTime sessionStart(QString path) {
        // .../sleep-YYYYmmdd-HHMMSS.slg.part
        QString base = QFileInfo(path).fileName();
        if (!base.startsWith("sleep-")) return {};
        return QDateTime::fromString(base.mid(6, 15), "yyyyMMdd-HHmmss");
    }
    static QString num(const QJsonValue &v, int prec = 1) { return v.isDouble() ? QString::number(v.toDouble(), 'f', prec) : QStringLiteral("–"); }

    void readLast() {
        m_haveLast = false; m_lastTitle.clear(); m_lastRange.clear(); m_lastDuration.clear(); m_lastRei.clear();
        m_lastReiDetail.clear(); m_lastBreathing.clear(); m_lastNote.clear();
        QFileInfoList done = QDir(m_dir).entryInfoList({"sleep-*.slg"}, QDir::Files, QDir::Name);
        QFileInfo newest = done.isEmpty() ? QFileInfo() : done.last();
        QJsonObject r;
        QFile jf(m_dir + "/last_result.json");
        if (jf.open(QIODevice::ReadOnly)) r = QJsonDocument::fromJson(jf.readAll()).object();
        if (!newest.exists() && r.isEmpty()) return;
        m_haveLast = true;
        const QString newestName = newest.fileName();
        const bool resultMatches = !r.isEmpty() && (newestName.isEmpty() || r.value("session").toString() == newestName);
        QDateTime start = newest.exists() ? sessionStart(newestName) : QDateTime();
        QDateTime end = newest.exists() ? newest.lastModified() : QDateTime();
        if (resultMatches && r.contains("start")) start = QDateTime::fromString(r.value("start").toString(), Qt::ISODate);
        if (resultMatches && r.contains("end")) end = QDateTime::fromString(r.value("end").toString(), Qt::ISODate);
        if (start.isValid()) {
            QDate d = end.isValid() ? end.date() : start.date();
            m_lastTitle = d == QDate::currentDate() ? "Today" : d == QDate::currentDate().addDays(-1) ? "Last night" : d.toString("ddd d MMM");
            m_lastRange = start.toString("ddd HH:mm") + (end.isValid() ? "  →  " + end.toString("HH:mm") : QString());
            if (resultMatches && r.value("duration_h").isDouble()) m_lastDuration = fmtDur(qint64(r.value("duration_h").toDouble() * 3600));
            else if (end.isValid()) m_lastDuration = fmtDur(start.secsTo(end));
        }
        if (resultMatches && r.value("ok").toBool(true)) {
            QJsonValue rei = r.value("rei_mean_per_h");
            m_lastRei = rei.isDouble() ? num(rei) + " / h" : QStringLiteral("–");
            m_lastReiDetail = QString("accel %1  ·  gyro %2").arg(num(r.value("rei_acc_per_h")), num(r.value("rei_gyro_per_h")));
            if (r.value("breathing_rate_median_bpm").isDouble()) m_lastBreathing = num(r.value("breathing_rate_median_bpm")) + " breaths/min";
            m_lastNote = "Hayano 2024 estimate · not a diagnosis";
        } else if (resultMatches) {
            m_lastRei = "–"; m_lastNote = "analysis failed on the Mac";
        } else {
            m_lastRei = "–";
            m_lastNote = r.isEmpty() ? "not analysed yet (Mac sync)" : "newer session not analysed yet";
        }
    }

signals:
    void changed();
private:
    QString m_dir; QTimer m_timer;
    QString m_state, m_stateLabel, m_stateDetail, m_storage;
    bool m_recording = false, m_daemon = false, m_haveLast = false;
    QString m_lastTitle, m_lastRange, m_lastDuration, m_lastRei, m_lastReiDetail, m_lastBreathing, m_lastNote;
};

int main(int argc, char *argv[]) {
    QGuiApplication app(argc, argv);
    app.setApplicationName("asteroid-sleep");
    SleepMonitor mon;
    // QQuickView (like AsteroidApp) so the root Item is sized to the screen
    QQuickView view;
    view.rootContext()->setContextProperty("Sleep", &mon);
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.setColor(Qt::black);
    view.setSource(QUrl(QStringLiteral("qrc:/SleepMonitor/main.qml")));
    view.setFlags(Qt::FramelessWindowHint);
    view.resize(app.primaryScreen()->size());
    view.showFullScreen();
    QObject::connect(view.engine(), &QQmlEngine::quit, &app, &QCoreApplication::quit);
    if (view.status() == QQuickView::Error) return 1;
    return app.exec();
}

#include "main.moc"
