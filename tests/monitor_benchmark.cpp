#include <algorithm>
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTemporaryDir>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include "appearance.h"
#include "Database.h"
#include "DesktopService.h"
#include "Heartbeat.h"
#include "system_monitor.h"

namespace {
void wait_for(int milliseconds) {
    QEventLoop loop;
    QTimer::singleShot(milliseconds, &loop, &QEventLoop::quit);
    loop.exec();
}

template <typename Ready> bool wait_until(Ready ready) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (!ready()) {
        if (elapsed.elapsed() >= 30000)
            return false;
        wait_for(10);
    }
    return true;
}

Heartbeat::process_sample own_sample(const Heartbeat::system_sample &sample) {
    for (const auto &row : sample.processes)
        if (row.sample.pid == QCoreApplication::applicationPid())
            return row.sample;
    return {};
}

bool measure(QTextStream &output, int records) {
    QTemporaryDir directory;
    if (!directory.isValid())
        return false;
    const auto path = directory.filePath("library.db");
    {
        Database database(path);
        QVector<app_record> apps;
        for (int i = 0; i < records; ++i) {
            app_record app;
            app.name = QStringLiteral("Fixture %1").arg(i);
            app.path = QCoreApplication::applicationFilePath();
            app.target_kind = "executable";
            app.arguments = QString::number(i);
            apps.append(app);
        }
        if (!apps.isEmpty())
            database.import_records(apps);
        QSettings settings(directory.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("onboarding/completed", false);
    }
    DesktopService service(nullptr, directory.path(), path);
    if (!wait_until([&] { return service.is_ready(); }) || service.catalog().applications.size() != records)
        return false;
    QWidget parent;
    appearance::apply(service.settings);
    auto &monitor = SystemMonitor::for_service(service);
    auto *layout = new QVBoxLayout(&parent);
    auto *panel = monitor.create_page(&parent);
    layout->addWidget(panel);
    parent.resize(960, 720);
    // Each phase includes the regular library heartbeat. Avoid measuring a cold database or a stale panel.
    for (const auto duration : {-1, 0, 5, 60}) {
        if (!monitor.set_history_minutes(0) || (duration > 0 && !monitor.set_history_minutes(duration)))
            return false;
        monitor.set_observing(duration >= 0);
        QElapsedTimer elapsed;
        elapsed.start();
        qint64 first_paint = -1;
        qint64 ready = -1;
        if (duration >= 0) {
            parent.show();
            if (!panel->isVisible() || panel->grab().isNull())
                return false;
            first_paint = elapsed.elapsed();
            if (!wait_until([&] { return monitor.running(0, 1, true).value("windows_ready").toBool(); }))
                return false;
            ready = elapsed.elapsed();
        }
        wait_for(UsageHistory::interval_ms + 300);
        if (panel->isVisible() != (duration >= 0))
            return false;
        int samples = 0;
        const auto readings = QObject::connect(&monitor, &SystemMonitor::updated, &parent, [&] { ++samples; });
        const auto start = Heartbeat::sample_system(true, true);
        const auto before = own_sample(start);
        elapsed.restart();
        wait_for(5 * UsageHistory::interval_ms);
        QObject::disconnect(readings);
        const auto end = Heartbeat::sample_system(true, true);
        const auto after = own_sample(end);
        const auto time = elapsed.elapsed();
        const auto capacity = end.cpu_seconds - start.cpu_seconds;
        if (!before.start_time || after.start_time != before.start_time || before.cpu_seconds < 0 ||
            after.cpu_seconds < before.cpu_seconds || capacity <= 0 || after.memory_bytes < 0)
            return false;
        const auto cpu = 100.0 * (after.cpu_seconds - before.cpu_seconds) / capacity;
        const auto kept = monitor.history(0, 0).value("total").toInt();
        const bool visible = panel->isVisible();
        if (visible != (duration >= 0) || (visible && !samples) || (duration > 0 && !kept))
            return false;
        parent.hide();
        if (panel->isVisible())
            return false;
        output << records << ',' << duration << ',' << end.processes.size() << ',' << time << ',' << cpu << ','
               << after.memory_bytes << ',' << kept << ',' << first_paint << ',' << ready << ',' << int(visible) << ','
               << samples << Qt::endl;
    }
    return true;
}
}

int main(int argc, char **argv) {
    // Exercise the real panel without reading personal window titles.
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication application(argc, argv);
    application.setQuitOnLastWindowClosed(false);
    QTextStream output(stdout);
    output << "records,history_minutes_minus1_idle,processes,interval_ms,own_cpu_percent,own_rss_bytes,"
              "frames,first_paint_ms,live_rows_ms,visible,updates"
           << Qt::endl;
    for (int count : {0, 1000})
        if (!measure(output, count))
            return 1;
    Heartbeat::system_sample source;
    source.available = true;
    source.memory_bytes = 6400000000;
    source.total_memory_bytes = 16000000000;
    for (quint32 pid = 1; pid <= 512; ++pid) {
        const auto name = QStringLiteral("Fixture-%1").arg((pid - 1) / 2);
        source.processes.append({{pid, 1, 0, 1000000}, name, "/synthetic/" + name});
    }
    output << "synthetic_processes,minutes,frames,estimated_buffer_bytes,own_rss_bytes,median_append_us,p95_append_us"
           << Qt::endl;
    for (const auto duration : {5, 60}) {
        UsageHistory buffer;
        buffer.set_retention(duration);
        QVector<qint64> times;
        // Simulate enough process groups to exercise storage limits even in a small test sandbox.
        for (int i = 1; i <= duration * 60000 / UsageHistory::interval_ms; ++i) {
            const auto time = i * UsageHistory::interval_ms;
            source.cpu_seconds = i * 20.0;
            source.idle_seconds = i * 10.0;
            for (auto &row : source.processes)
                row.sample.cpu_seconds = i * (10.0 / source.processes.size());
            QElapsedTimer elapsed;
            elapsed.start();
            buffer.append(source, time, time);
            times.append(elapsed.nsecsElapsed() / 1000);
        }
        if (buffer.storage_bytes() > UsageHistory::max_bytes || buffer.frames().empty())
            return 1;
        std::ranges::sort(times);
        output << source.processes.size() << ',' << duration << ',' << buffer.frames().size() << ','
               << buffer.storage_bytes() << ',' << own_sample(Heartbeat::sample_system(true, false)).memory_bytes << ','
               << times[times.size() / 2] << ',' << times[times.size() * 95 / 100] << Qt::endl;
    }
}
