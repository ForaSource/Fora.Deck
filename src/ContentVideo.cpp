#include <cmath>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QImage>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QStandardPaths>

#ifdef __linux__
#include "Application.h"
#endif
#include "ContentVideo.h"
#include "ContentWorker.h"

namespace {
QString demuxer(const QString &extension) {
    static const QHash<QString, QString> formats = {
        {"mp4", "mov"}, {"mov", "mov"}, {"m4v", "mov"},  {"mkv", "matroska"}, {"webm", "matroska"},
        {"avi", "avi"}, {"wmv", "asf"}, {"mpg", "mpeg"}, {"mpeg", "mpeg"},    {"m2ts", "mpegts"},
        {"flv", "flv"}, {"ogv", "ogg"}, {"3gp", "mov"}};
    return formats.value(extension);
}

QString executable() {
    // Never search the indexed directory or relative PATH entries for an executable.
    static const auto program = [] {
        auto paths = qEnvironmentVariable("PATH").split(QDir::listSeparator(), Qt::SkipEmptyParts);
        paths.removeIf([](const auto &path) { return !QDir::isAbsolutePath(path); });
        paths.prepend(QCoreApplication::applicationDirPath());
        return QStandardPaths::findExecutable("ffmpeg", paths);
    }();
    return program;
}
}

bool content_video::supported(const QString &extension) {
    return !demuxer(extension).isEmpty();
}

bool content_video::available() {
    return !executable().isEmpty();
}

QVector<content_index::frame> content_video::extract(const QString &path, ContentWorker &encoder,
                                                     const content_index::cancellation &cancelled) {
    const auto type = demuxer(QFileInfo(path).suffix().toLower());
    if (!available() || type.isEmpty() || cancelled())
        return {};
    constexpr int side = 224;
    constexpr int frame_bytes = side * side * 3;
    constexpr int frame_limit = 1440;
    QProcess process;
#ifdef __linux__
    auto environment = Application::environment();
#else
    auto environment = QProcessEnvironment::systemEnvironment();
#endif
    environment.remove("FFREPORT");
    process.setProcessEnvironment(environment);
    process.setWorkingDirectory(QCoreApplication::applicationDirPath());
    // Force a local container, disallow playlists and network protocols, and ignore sound and attachments.
    const QStringList arguments = {"-nostdin",
                                   "-hide_banner",
                                   "-nostats",
                                   "-loglevel",
                                   "info",
                                   "-max_alloc",
                                   "268435456",
                                   "-threads",
                                   "2",
                                   "-max_pixels",
                                   "40000000",
                                   "-filter_threads",
                                   "1",
                                   "-protocol_whitelist",
                                   "file",
                                   "-f",
                                   type,
                                   "-i",
                                   QFileInfo(path).absoluteFilePath(),
                                   "-map",
                                   "0:V:0",
                                   "-an",
                                   "-sn",
                                   "-dn",
                                   "-frames:v",
                                   QString::number(frame_limit),
                                   "-vf",
                                   "setpts=PTS-STARTPTS,select=isnan(prev_selected_t)+gte(t-prev_selected_t\\,5),"
                                   "scale=224:224:flags=bilinear,format=rgb24,showinfo",
                                   "-fps_mode",
                                   "passthrough",
                                   "-threads",
                                   "1",
                                   "-c:v",
                                   "rawvideo",
                                   "-f",
                                   "rawvideo",
                                   "pipe:1"};
    process.start(executable(), arguments, QIODevice::ReadOnly);
    if (!process.waitForStarted(5000))
        return {};
    const auto stop = qScopeGuard([&] {
        if (process.state() != QProcess::NotRunning) {
            process.kill();
            process.waitForFinished(2000);
        }
    });
    QByteArray pixels, lines;
    QVector<content_index::frame> result;
    QVector<qint64> times;
    // Use the timestamps of the selected frames, including on variable-frame-rate videos.
    const QRegularExpression timestamp(
        R"(^\[Parsed_showinfo_\d+ [^\]]*\]\s+n:\s*\d+\s+pts:.*?\bpts_time:([0-9.eE+-]+))");
    QElapsedTimer idle, elapsed;
    idle.start();
    elapsed.start();
    do {
        if (cancelled() || idle.elapsed() > 30000 || elapsed.elapsed() > 30 * 60 * 1000)
            return {};
        process.waitForReadyRead(100);
        lines += process.readAllStandardError();
        while (true) {
            auto newline = lines.indexOf('\n');
            if (newline < 0)
                break;
            const auto line = lines.left(newline);
            lines.remove(0, newline + 1);
            if (!line.startsWith("[Parsed_showinfo_") || !line.contains("pts_time:"))
                continue;
            const auto match = timestamp.match(QString::fromLatin1(line));
            bool ok = false;
            const auto seconds = match.captured(1).toDouble(&ok);
            if (!ok || !std::isfinite(seconds) || seconds < 0 || seconds > 1e9 || times.size() >= frame_limit + 1)
                return {};
            times.append(qRound64(seconds * 1000));
        }
        if (lines.size() > 65536)
            return {};
        pixels += process.readAllStandardOutput();
        while (pixels.size() >= frame_bytes) {
            if (cancelled() || result.size() >= frame_limit)
                return {};
            const QImage frame(reinterpret_cast<const uchar *>(pixels.constData()), side, side, side * 3,
                               QImage::Format_RGB888);
            auto vector = encoder.frame(frame);
            if (vector.isEmpty())
                return {};
            result.append({-1, std::move(vector)});
            pixels.remove(0, frame_bytes);
            idle.restart();
        }
    } while (process.state() != QProcess::NotRunning);
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0 || times.size() < result.size() ||
        !pixels.isEmpty())
        return {};
    for (qsizetype i = 0; i < result.size(); ++i)
        result[i].milliseconds = times[i];
    return result;
}
