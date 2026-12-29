#include <algorithm>
#include <optional>
#include <QByteArrayView>
#include <QDataStream>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtEndian>
#include <utility>

#include "ContentSpeech.h"
#include "ContentVideo.h"
#include "ProcessingBudget.h"

namespace {
using content_speech::segment;
using cancellation = std::function<bool()>;
constexpr int sample_rate = 16000;
constexpr int bytes_per_ms = sample_rate * 2 / 1000;
constexpr int block_ms = 120000;
constexpr int overlap_ms = 4000;
constexpr int max_json_bytes = 1024 * 1024;
constexpr int max_characters = 2 * 1024 * 1024;

void stop(QProcess &process) {
    if (process.state() != QProcess::NotRunning) {
        process.kill();
        process.waitForFinished(2000);
    }
}

bool audible(QByteArrayView samples) {
    // Ignore digital silence, rounding noise and isolated clicks. Whisper can invent text in such gaps.
    int active = 0;
    for (qsizetype i = 0; i + 1 < samples.size(); i += 2)
        if (qAbs(int(qFromLittleEndian<qint16>(samples.data() + i))) >= 32 && ++active >= sample_rate / 100)
            return true;
    return false;
}

QByteArray wav_header(quint32 size) {
    // whisper-cli reads a complete WAV from stdin. Keep the decoded audio off disk.
    QByteArray header;
    QDataStream out(&header, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF", 4);
    out << quint32(size + 36);
    out.writeRawData("WAVEfmt ", 8);
    out << quint32(16) << quint16(1) << quint16(1) << quint32(sample_rate) << quint32(sample_rate * 2) << quint16(2)
        << quint16(16);
    out.writeRawData("data", 4);
    out << size;
    return header;
}

void remove_overlap(const QVector<segment> &segments, qsizetype previous_count, segment &current) {
    // At block boundaries the recognizer may split the same words into different sentences.
    static const QRegularExpression word(R"([\p{L}\p{M}\p{N}]+)");
    constexpr qsizetype word_limit = 32;
    QStringList suffix, prefix;
    QList<qsizetype> starts;
    for (auto i = previous_count; i > 0 && suffix.size() < word_limit; --i) {
        const auto &previous = segments[i - 1];
        if (previous.end_ms <= current.start_ms)
            break;
        auto before = word.globalMatch(previous.text);
        QStringList words;
        while (before.hasNext())
            words.append(before.next().captured().toCaseFolded());
        suffix = words + suffix;
    }
    auto after = word.globalMatch(current.text);
    while (after.hasNext() && prefix.size() <= word_limit) {
        const auto match = after.next();
        prefix.append(match.captured().toCaseFolded());
        starts.append(match.capturedStart());
    }
    for (auto count = std::min({suffix.size(), prefix.size(), word_limit}); count > 0; --count) {
        if (suffix.last(count) == prefix.first(count)) {
            current.text = count == prefix.size() ? QString() : current.text.mid(starts[count]);
            current.start_ms = segments[previous_count - 1].end_ms;
            break;
        }
    }
}

bool transcribe(const QByteArray &pcm, qint64 offset, const QString &program, const QString &model,
                const cancellation &cancelled, QVector<segment> &result, qsizetype &characters) {
    if (!audible(pcm))
        return true;
    QTemporaryDir directory;
    if (!directory.isValid())
        return false;
    QFile json(directory.filePath("transcript.json"));
    QProcess process;
    content_video::configure_process(process);
    process.setWorkingDirectory(directory.path());
    process.setStandardErrorFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    const auto cleanup = qScopeGuard([&] { stop(process); });
    const auto threads = QString::number(processing_budget::threads(2));
    process.start(program, {"-m", model, "-ng", "-t", threads, "-l", "auto", "-oj", "-of", "transcript", "-f", "-"},
                  QIODevice::WriteOnly);
    if (!process.waitForStarted(5000))
        return false;
    const processing_budget::ChildProcess child(process.processId());
    if (process.write(wav_header(quint32(pcm.size()))) != 44 || process.write(pcm) != pcm.size())
        return false;
    process.closeWriteChannel();
    QElapsedTimer elapsed;
    elapsed.start();
    while (process.state() != QProcess::NotRunning) {
        if (cancelled() || elapsed.elapsed() > 20 * 60 * 1000 || json.size() > max_json_bytes)
            return false;
        process.waitForFinished(100);
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0 || !json.open(QIODevice::ReadOnly) ||
        json.size() > max_json_bytes)
        return false;
    const auto data = QJsonDocument::fromJson(json.read(max_json_bytes)).object().value("transcription");
    if (!data.isArray())
        return false;
    const auto previous_count = result.size();
    const auto entries = data.toArray();
    for (const auto &entry : entries) {
        if (cancelled())
            return false;
        const auto fields = entry.toObject();
        const auto times = fields.value("offsets").toObject();
        if (!fields.value("text").isString() || !times.value("from").isDouble() || !times.value("to").isDouble())
            return false;
        const auto start = times.value("from").toInteger(-1);
        const auto end = qMin<qint64>(times.value("to").toInteger(-1), pcm.size() / bytes_per_ms);
        auto text = fields.value("text").toString().simplified();
        if (start < 0 || start >= end || text.isEmpty() || (text.startsWith('[') && text.endsWith(']')) ||
            !audible(QByteArrayView(pcm).sliced(start * bytes_per_ms, (end - start) * bytes_per_ms)))
            continue;
        segment item{offset + start, offset + end, std::move(text)};
        if (previous_count && start < overlap_ms && item.start_ms < result[previous_count - 1].end_ms) {
            const auto &previous = result[previous_count - 1];
            if (item.end_ms <= previous.end_ms)
                continue;
            remove_overlap(result, previous_count, item);
        }
        if (item.text.isEmpty())
            continue;
        characters += item.text.size();
        if (characters > max_characters || result.size() >= 65536)
            return false;
        result.append(std::move(item));
    }
    return true;
}
}

bool content_speech::supported(const QString &extension) {
    return !content_video::media_demuxer(extension).isEmpty();
}

bool content_speech::available(const QString &model) {
    return !content_video::local_file(model).isEmpty() && content_video::available() &&
           !content_video::executable("whisper-cli").isEmpty();
}

bool content_speech::extract(const QString &path, const QString &model, const std::function<bool()> &cancelled,
                             QVector<segment> &out) {
    out.clear();
    const auto type = content_video::media_demuxer(QFileInfo(path).suffix());
    if (type.isEmpty() || !processing_budget::ready(cancelled))
        return false;
    const auto input = content_video::local_file(path);
    const auto weights = content_video::local_file(model);
    if (input.isEmpty() || weights.isEmpty())
        return false;
    const auto decoder = content_video::executable("ffmpeg");
    const auto recognizer = content_video::executable("whisper-cli");
    if (decoder.isEmpty() || recognizer.isEmpty())
        return false;
    QProcess process;
    content_video::configure_process(process);
    const auto cleanup = qScopeGuard([&] { stop(process); });
    // Force a local container. Let FFmpeg choose its preferred audio track and preserve any initial delay.
    const QStringList arguments = {"-nostdin",
                                   "-loglevel",
                                   "error",
                                   "-xerror",
                                   "-max_alloc",
                                   "268435456",
                                   "-threads",
                                   QString::number(processing_budget::threads(2)),
                                   "-max_pixels",
                                   "40000000",
                                   "-filter_threads",
                                   "1",
                                   "-protocol_whitelist",
                                   "file",
                                   "-f",
                                   type,
                                   "-i",
                                   input,
                                   "-vn",
                                   "-sn",
                                   "-dn",
                                   "-af",
                                   "aresample=16000:async=1:first_pts=0",
                                   "-ac",
                                   "1",
                                   "-c:a",
                                   "pcm_s16le",
                                   "-f",
                                   "s16le",
                                   "pipe:1"};
    process.start(decoder, arguments, QIODevice::ReadOnly);
    if (!process.waitForStarted(5000))
        return false;
    std::optional<processing_budget::ChildProcess> decoder_child(std::in_place, process.processId());
    QVector<segment> result;
    qsizetype characters = 0;
    qint64 offset = 0;
    QElapsedTimer idle, decoding;
    idle.start();
    decoding.start();
    qint64 decoded_for_ms = 0;
    QByteArray pcm, errors;
    constexpr int block_bytes = block_ms * bytes_per_ms;
    constexpr int step_ms = block_ms - overlap_ms;
    // Pace the pipe in smaller batches without changing Whisper's context or overlap.
    qsizetype batch_end = processing_budget::io_batch(block_bytes);
    while (process.state() != QProcess::NotRunning || process.bytesAvailable()) {
        if (cancelled() || idle.elapsed() > 30000 || decoded_for_ms + decoding.elapsed() > 30 * 60 * 1000)
            return false;
        if (!process.bytesAvailable())
            process.waitForReadyRead(100);
        // Buffered samples can still need a full Whisper run after FFmpeg exits.
        if (process.state() == QProcess::NotRunning)
            decoder_child.reset();
        errors += process.readAllStandardError();
        if (errors.size() > 65536)
            return false;
        const auto bytes = process.read(batch_end - pcm.size());
        if (bytes.isEmpty())
            continue;
        pcm += bytes;
        if (pcm.size() == batch_end) {
            decoded_for_ms += decoding.elapsed();
            if (!processing_budget::ready(cancelled))
                return false;
            if (pcm.size() == block_bytes) {
                if (!transcribe(pcm, offset, recognizer, weights, cancelled, result, characters))
                    return false;
                pcm.remove(0, step_ms * bytes_per_ms);
                offset += step_ms;
            }
            batch_end = std::min<qsizetype>(block_bytes, pcm.size() + processing_budget::io_batch(block_bytes));
            decoding.restart();
        }
        idle.restart();
    }
    decoder_child.reset();
    if (process.exitStatus() != QProcess::NormalExit || pcm.size() % 2 || cancelled())
        return false;
    if (process.exitCode() != 0) {
        // Audio-only output cannot be created for a valid video without an audio track.
        errors += process.readAllStandardError();
        return !offset && pcm.isEmpty() && errors.contains("does not contain any stream");
    }
    if ((!offset || pcm.size() > overlap_ms * bytes_per_ms) &&
        (!processing_budget::ready(cancelled) ||
         !transcribe(pcm, offset, recognizer, weights, cancelled, result, characters)))
        return false;
    if (cancelled())
        return false;
    out = std::move(result);
    return true;
}
