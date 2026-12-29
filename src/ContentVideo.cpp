#include <cmath>
#include <optional>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QStandardPaths>
#include <utility>

#ifdef __linux__
#include "Application.h"
#endif
#include "ContentVideo.h"
#include "ContentWorker.h"
#include "ProcessingBudget.h"

namespace {
constexpr int side = 224;
constexpr int frame_bytes = side * side * 3;
constexpr qint64 interval_ms = 5000;
constexpr qint64 maximum_ms = 1'000'000'000'000;

bool local_path(const QString &path) {
    const auto normalized = QDir::fromNativeSeparators(path);
    return QDir::isAbsolutePath(normalized) && !normalized.startsWith("//") && !normalized.startsWith(':') &&
           !normalized.contains(QChar::Null);
}
}

QString content_video::local_file(const QString &path) {
    if (!local_path(path))
        return {};
    const QFileInfo file(path);
    if (!file.isFile() || !file.isReadable() || file.size() <= 0)
        return {};
    const auto resolved = file.canonicalFilePath();
    return local_path(resolved) ? resolved : QString{};
}

void content_video::configure_process(QProcess &process) {
#ifdef __linux__
    auto environment = Application::environment();
#else
    auto environment = QProcessEnvironment::systemEnvironment();
#endif
    environment.remove("FFREPORT");
    process.setProcessEnvironment(environment);
    process.setWorkingDirectory(QCoreApplication::applicationDirPath());
}

namespace {
bool playback_times(const QString &input, const QString &type, qint64 &position_ms, qint64 &offset_ms) {
    const auto probe = content_video::executable("ffprobe");
    if (probe.isEmpty())
        return true;
    QProcess process;
    content_video::configure_process(process);
    process.setStandardErrorFile(QProcess::nullDevice());
    QStringList arguments;
    arguments << "-v" << "error" << "-max_alloc" << "268435456" << "-analyzeduration" << "1000000"
              << "-probesize" << "8388608" << "-protocol_whitelist" << "file" << "-f" << type << "-show_entries"
              << "format=start_time,duration:stream=codec_type" << "-of" << "default=nw=1"
              << "-i" << input;
    process.start(probe, arguments, QIODevice::ReadOnly);
    if (!process.waitForFinished(1500)) {
        process.kill();
        process.waitForFinished(500);
        return false;
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
        return false;
    bool playable = false;
    for (const auto &line : process.readAllStandardOutput().split('\n')) {
        const auto value = line.trimmed();
        if (value == "codec_type=audio" || value == "codec_type=video") {
            playable = true;
            continue;
        }
        bool ok = false;
        const auto seconds = value.mid(value.indexOf('=') + 1).toDouble(&ok);
        if (!ok || !std::isfinite(seconds) || std::abs(seconds) > maximum_ms / 1000.0)
            continue;
        const auto ms = qRound64(seconds * 1000);
        if (value.startsWith("start_time="))
            offset_ms = ms;
        if (value.startsWith("duration=") && ms > 0 && position_ms >= ms)
            position_ms = qMax<qint64>(0, ms - 500);
    }
    return playable;
}

bool almost_identical(const QByteArray &first, const QByteArray &second) {
    // Ignore small compression changes while retaining cuts between differently coloured scenes.
    int difference = 0;
    const auto *a = reinterpret_cast<const uchar *>(first.constData());
    const auto *b = reinterpret_cast<const uchar *>(second.constData());
    for (int i = 0; i < frame_bytes; ++i) {
        difference += std::abs(a[i] - b[i]);
        if (difference > 3 * frame_bytes)
            return false;
    }
    return true;
}
}

QString content_video::demuxer(const QString &extension) {
    static const QHash<QString, QString> formats = {
        {"mp4", "mov"}, {"mov", "mov"}, {"m4v", "mov"},  {"mkv", "matroska"}, {"webm", "matroska"},
        {"avi", "avi"}, {"wmv", "asf"}, {"mpg", "mpeg"}, {"mpeg", "mpeg"},    {"m2ts", "mpegts"},
        {"flv", "flv"}, {"ogv", "ogg"}, {"3gp", "mov"}};
    return formats.value(extension.toLower());
}

QString content_video::media_demuxer(const QString &extension) {
    static const QHash<QString, QString> audio = {{"mp3", "mp3"},  {"wav", "wav"}, {"flac", "flac"}, {"ogg", "ogg"},
                                                  {"opus", "ogg"}, {"m4a", "mov"}, {"aac", "aac"}};
    const auto type = audio.value(extension.toLower());
    return type.isEmpty() ? demuxer(extension) : type;
}

QString content_video::executable(const QString &name) {
    // Never search the indexed directory or relative PATH entries for an executable.
    if (name.isEmpty() || name.contains('/') || name.contains('\\') || name.contains(':') || name.contains(QChar::Null))
        return {};
    auto paths = qEnvironmentVariable("PATH").split(QDir::listSeparator(), Qt::SkipEmptyParts);
    paths.prepend(QCoreApplication::applicationDirPath());
    paths.removeIf([](const auto &path) { return !local_path(path); });
#ifdef Q_OS_WIN
    const auto program = name.endsWith(".exe", Qt::CaseInsensitive) ? name : name + ".exe";
#else
    const auto &program = name;
#endif
    return paths.isEmpty() ? QString{} : QStandardPaths::findExecutable(program, paths);
}

bool content_video::supported(const QString &extension) {
    return !demuxer(extension).isEmpty();
}

bool content_video::available() {
    return !executable("ffmpeg").isEmpty();
}

bool content_video::can_seek() {
    return !executable("ffplay").isEmpty();
}

bool content_video::play_from(const QString &path, qint64 milliseconds) {
    const auto type = media_demuxer(QFileInfo(path).suffix());
    const auto program = executable("ffplay");
    if (program.isEmpty() || type.isEmpty() || milliseconds < 0 || milliseconds > maximum_ms)
        return false;
    const auto input = local_file(path);
    qint64 offset_ms = 0;
    if (input.isEmpty() || !playback_times(input, type, milliseconds, offset_ms))
        return false;
    QProcess process;
    configure_process(process);
    process.setProgram(program);
    // ffplay seeks to a preceding keyframe. Its filters use the original stream timeline.
    const auto trim = QString::number(milliseconds + offset_ms) + "ms";
    QStringList arguments;
    arguments << "-hide_banner" << "-loglevel" << "error" << "-nostats" << "-autoexit" << "-sn"
              << "-max_alloc" << "268435456" << "-max_pixels" << "40000000" << "-protocol_whitelist"
              << "file" << "-f" << type << "-ss" << QString::number(milliseconds) + "ms" << "-vf"
              << "trim=start=" + trim << "-af" << "atrim=start=" + trim << "-i" << input;
    process.setArguments(arguments);
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
    return process.startDetached();
}

QImage content_video::preview_frame(const QString &path, qint64 milliseconds,
                                    const content_index::cancellation &cancelled) {
    if (cancelled() || milliseconds < 0 || milliseconds > maximum_ms)
        return {};
    const auto type = demuxer(QFileInfo(path).suffix());
    const auto program = executable("ffmpeg");
    const auto input = local_file(path);
    if (type.isEmpty() || program.isEmpty() || input.isEmpty())
        return {};
    QProcess process;
    configure_process(process);
    process.setStandardErrorFile(QProcess::nullDevice());
    // Keep display proportions for anamorphic and portrait video. Decode one frame, never a cover image.
    QStringList arguments;
    arguments << "-nostdin" << "-hide_banner" << "-nostats" << "-loglevel" << "error" << "-xerror"
              << "-max_alloc" << "268435456" << "-threads" << "2" << "-max_pixels" << "40000000"
              << "-filter_threads" << "1" << "-protocol_whitelist" << "file" << "-f" << type << "-ss"
              << QString::number(milliseconds) + "ms" << "-i" << input << "-map" << "0:V:0"
              << "-an" << "-sn" << "-dn" << "-frames:v" << "1" << "-vf"
              << "scale=w='max(1,min(1280,round(720*dar)))':h='max(1,min(720,round(1280/dar)))':flags=bilinear,"
                 "setsar=1,format=rgb24"
              << "-threads" << "1" << "-c:v" << "ppm" << "-f" << "image2pipe" << "pipe:1";
    process.start(program, arguments, QIODevice::ReadOnly);
    const auto stop = qScopeGuard([&] {
        if (process.state() != QProcess::NotRunning) {
            process.kill();
            process.waitForFinished(1000);
        }
    });
    if (!process.waitForStarted(2000))
        return {};
    QByteArray bytes;
    QElapsedTimer elapsed;
    elapsed.start();
    do {
        if (cancelled() || elapsed.elapsed() > 8000)
            return {};
        process.waitForReadyRead(60);
        bytes += process.readAllStandardOutput();
        if (bytes.size() > 1280 * 720 * 3 + 1024)
            return {};
    } while (process.state() != QProcess::NotRunning);
    if (cancelled() || process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0 ||
        !bytes.startsWith("P6"))
        return {};
    return QImage::fromData(bytes, "PPM");
}

QVector<content_index::frame> content_video::extract(const QString &path, ContentWorker &encoder,
                                                     const content_index::cancellation &cancelled,
                                                     QVector<content_index::frame> *checkpoint) {
    if (!processing_budget::ready(cancelled))
        return {};
    auto result = checkpoint ? std::exchange(*checkpoint, {}) : QVector<content_index::frame>{};
    if (result.size() == frame_limit)
        return result;
    const auto type = demuxer(QFileInfo(path).suffix());
    const auto program = executable("ffmpeg");
    const auto input = local_file(path);
    if (program.isEmpty() || type.isEmpty() || input.isEmpty() || result.size() > frame_limit)
        return {};
    const auto resume_ms = result.isEmpty() ? -1 : result.constLast().milliseconds;
    if (resume_ms < -1 || resume_ms > maximum_ms)
        return {};
    QProcess process;
    configure_process(process);
    // Keep the original timeline across seeks. A cut does not shift the periodic sample grid.
    QStringList arguments;
    arguments << "-nostdin" << "-hide_banner" << "-nostats" << "-loglevel" << "info" << "-xerror"
              << "-max_alloc" << "268435456" << "-threads" << QString::number(processing_budget::threads(2))
              << "-max_pixels" << "40000000"
              << "-filter_threads" << "1" << "-protocol_whitelist" << "file" << "-f" << type << "-copyts"
              << "-start_at_zero";
    if (resume_ms > interval_ms)
        arguments << "-ss" << QString::number(resume_ms - interval_ms) + "ms";
    arguments << "-i" << input << "-map" << "0:V:0" << "-an" << "-sn" << "-dn" << "-frames:v"
              << QString::number(frame_limit) << "-vf"
              << "settb=1/1000,select='isnan(prev_selected_t)+gt(floor(t/5),floor(prev_selected_t/5))"
                 "+gte(t-prev_selected_t,0.5)*gte(scene,0.18)',scale=224:224:flags=bilinear,format=rgb24,showinfo"
              << "-fps_mode" << "passthrough" << "-threads" << "1" << "-c:v" << "rawvideo" << "-f" << "rawvideo"
              << "pipe:1";
    process.start(program, arguments, QIODevice::ReadOnly);
    if (!process.waitForStarted(5000))
        return {};
    std::optional<processing_budget::ChildProcess> child(std::in_place, process.processId());
    const auto stop = qScopeGuard([&] {
        if (process.state() != QProcess::NotRunning) {
            process.kill();
            process.waitForFinished(2000);
        }
    });
    const content_index::cancellation interrupted = [&] {
        if (!cancelled())
            return false;
        if (checkpoint)
            *checkpoint = std::move(result);
        return true;
    };
    QByteArray pixels, lines, pending;
    qint64 pending_ms = -1;
    bool pending_periodic = false;
    const auto encode_pending = [&] {
        // The last committed frame is replayed only to recognize duplicates across a pause.
        if (pending.isEmpty() || pending_ms == resume_ms)
            return true;
        const QImage frame(reinterpret_cast<const uchar *>(pending.constData()), side, side, side * 3,
                           QImage::Format_RGB888);
        auto vector = encoder.frame(frame);
        if (vector.isEmpty())
            return false;
        result.append({pending_ms, std::move(vector)});
        return true;
    };
    QVector<qint64> times;
    qsizetype consumed = 0;
    // showinfo and rawvideo travel over independent pipes. Pair them before discarding duplicates.
    const QRegularExpression timestamp(R"(^\[Parsed_showinfo_\d+ [^\]]*\]\s+n:\s*\d+\s+pts:\s*(-?\d+)\s+pts_time:)");
    QElapsedTimer idle, elapsed;
    idle.start();
    elapsed.start();
    qint64 paused_ms = 0;
    do {
        if (interrupted() || idle.elapsed() > 30000 || elapsed.elapsed() - paused_ms > 30 * 60 * 1000)
            return {};
        process.waitForReadyRead(100);
        if (process.state() == QProcess::NotRunning)
            child.reset();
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
            const auto milliseconds = match.captured(1).toLongLong(&ok);
            if (!ok || milliseconds < 0 || milliseconds > maximum_ms || times.size() >= frame_limit + 1)
                return {};
            times.append(milliseconds);
        }
        if (lines.size() > 65536)
            return {};
        pixels += process.readAllStandardOutput();
        while (pixels.size() >= frame_bytes && consumed < times.size()) {
            // Only yield at a paired frame. Time spent waiting for the budget is not decoder time.
            const auto before = elapsed.elapsed();
            if (!processing_budget::ready(interrupted))
                return {};
            paused_ms += elapsed.elapsed() - before;
            idle.restart();
            const auto ms = times[consumed++];
            const auto current = pixels.left(frame_bytes);
            pixels.remove(0, frame_bytes);
            if (ms < resume_ms || ms <= pending_ms)
                continue;
            const bool periodic = consumed == 1 || ms / interval_ms > times[consumed - 2] / interval_ms;
            if (!pending.isEmpty() && almost_identical(pending, current)) {
                // Prefer a stable periodic frame to a nearly identical frame on the cut.
                if (pending_periodic || !periodic)
                    continue;
            } else {
                if (!encode_pending())
                    return {};
                if (result.size() == frame_limit)
                    return result;
            }
            pending = current;
            pending_ms = ms;
            pending_periodic = periodic || ms == resume_ms;
        }
    } while (process.state() != QProcess::NotRunning);
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0 || !pixels.isEmpty() || consumed == 0 ||
        !processing_budget::ready(interrupted) || !encode_pending())
        return {};
    return result;
}
