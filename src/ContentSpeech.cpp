#include <algorithm>
#include <array>
#include <optional>
#include <QByteArrayView>
#include <QCache>
#include <QDataStream>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtEndian>
#include <tuple>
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

// whisper.cpp uses different IDs for the model's ftype and an individual GGML tensor's type.
struct weight_format {
    int file_type;
    int tensor_type;
    int bytes_per_32;
};
constexpr std::array formats{weight_format{0, 0, 128}, weight_format{1, 1, 64}, weight_format{2, 2, 18},
                             weight_format{3, 3, 20},  weight_format{7, 8, 34}, weight_format{8, 6, 22},
                             weight_format{9, 7, 24}};
struct tensor {
    int type;
    int columns;
    int rows = 1;
    int channels = 1;
    bool operator==(const tensor &) const = default;
};

// Match whisper_model_load in whisper.cpp. GGML records can appear in any order.
QHash<QByteArray, tensor> whisper_tensors(int state, int encoder, int decoder, int mels, int vocab, int type) {
    const int conv = type == 0 ? 0 : 1;
    QHash<QByteArray, tensor> tensors = {{"encoder.positional_embedding", {0, state, 1500}},
                                         {"encoder.conv1.weight", {conv, 3, mels, state}},
                                         {"encoder.conv2.weight", {conv, 3, state, state}},
                                         {"encoder.conv1.bias", {0, 1, state}},
                                         {"encoder.conv2.bias", {0, 1, state}},
                                         {"decoder.positional_embedding", {0, state, 448}},
                                         {"decoder.token_embedding.weight", {type, state, vocab}}};
    const auto norm = [&](const QByteArray &name) {
        tensors.insert(name + ".weight", {0, state});
        tensors.insert(name + ".bias", {0, state});
    };
    const auto attention = [&](const QByteArray &name) {
        norm(name + "_ln");
        tensors.insert(name + ".key.weight", {type, state, state});
        for (const auto *part : {".query", ".value", ".out"}) {
            tensors.insert(name + part + ".weight", {type, state, state});
            tensors.insert(name + part + ".bias", {0, state});
        }
    };
    norm("encoder.ln_post");
    norm("decoder.ln");
    for (int i = 0; i < encoder + decoder; ++i) {
        const auto block = i < encoder ? "encoder.blocks." + QByteArray::number(i) + '.'
                                       : "decoder.blocks." + QByteArray::number(i - encoder) + '.';
        norm(block + "mlp_ln");
        tensors.insert(block + "mlp.0.weight", {type, state, 4 * state});
        tensors.insert(block + "mlp.0.bias", {0, 4 * state});
        tensors.insert(block + "mlp.2.weight", {type, 4 * state, state});
        tensors.insert(block + "mlp.2.bias", {0, state});
        attention(block + "attn");
        if (i >= encoder)
            attention(block + "cross_attn");
    }
    return tensors;
}

bool valid_weights(const QString &path) {
    if (path.isEmpty())
        return false;
    // Search previews can ask repeatedly. Don't scan tensor headers for each keystroke.
    const auto stamp = [&] {
        const QFileInfo file(path);
        return std::tuple{file.size(), file.lastModified(), file.metadataChangeTime()};
    };
    const auto before = stamp();
    using result = std::pair<decltype(stamp()), bool>;
    static thread_local QCache<QString, result> cache(8);
    if (const auto *item = cache.object(path); item && item->first == before)
        return item->second;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const bool valid = content_speech::detail::valid_ggml(file);
    if (before != stamp())
        return false;
    cache.insert(path, new result(before, valid));
    return valid;
}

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

bool content_speech::detail::valid_ggml(QIODevice &input) {
    if (!input.isReadable() || input.isSequential() || !input.seek(0))
        return false;
    const auto size = input.size();
    QDataStream stream(&input);
    stream.setByteOrder(QDataStream::LittleEndian);
    std::array<qint32, 14> header{};
    for (auto &value : header)
        stream >> value;
    const auto [magic, vocab, audio_ctx, state, heads, encoder, text_ctx, text_state, text_heads, decoder, mels,
                precision, filter_rows, filter_cols] = header;
    if (stream.status() != QDataStream::Ok || magic != 0x67676d6c || audio_ctx != 1500 || text_ctx != 448 ||
        text_state != state || heads != state / 64 || text_heads != heads || decoder < 1 || decoder > encoder ||
        filter_rows != mels || filter_cols != 201)
        return false;
    // Keep local English and distilled models usable alongside the multilingual packages.
    if (!((state == 384 && encoder == 4) || (state == 512 && encoder == 6) || (state == 768 && encoder == 12) ||
          (state == 1024 && encoder == 24) || (state == 1280 && encoder == 32)) ||
        !(((vocab == 51864 || vocab == 51865) && mels == 80) || (vocab == 51866 && mels == 128 && encoder == 32)))
        return false;
    // GGML encodes quantization version 2 as a 2000 offset in the model header.
    const auto format =
        std::ranges::find(formats, precision >= 2000 ? precision - 2000 : precision, &weight_format::file_type);
    if (format == formats.end() || !input.seek(input.pos() + mels * filter_cols * 4))
        return false;
    qint32 tokens = 0;
    stream >> tokens;
    if (tokens < (vocab == 51864 ? 50256 : 50257) || tokens > vocab)
        return false;
    for (int i = 0; i < tokens; ++i) {
        qint32 length = 0;
        stream >> length;
        // The multilingual tokenizer has an empty token at index 50256.
        if (length < 0 || length > 128 || (length == 0 && i != 50256) || stream.skipRawData(length) != length)
            return false;
    }
    auto expected = whisper_tensors(state, encoder, decoder, mels, vocab, format->tensor_type);
    while (!expected.isEmpty()) {
        qint32 dimensions = 0, length = 0, type = 0;
        stream >> dimensions >> length >> type;
        if (dimensions < 1 || dimensions > 3 || length < 1 || length > 64)
            return false;
        std::array<qint32, 3> shape{1, 1, 1};
        for (int i = 0; i < dimensions; ++i)
            stream >> shape[i];
        const auto name = input.read(length);
        const auto entry = expected.find(name);
        if (stream.status() != QDataStream::Ok || name.size() != length || entry == expected.end() ||
            entry.value() != tensor{type, shape[0], shape[1], shape[2]})
            return false;
        expected.erase(entry);
        // Only multiply dimensions already matched to a known tensor, then seek past the weights.
        const qint64 elements = qint64(shape[0]) * shape[1] * shape[2];
        const auto bytes = type == 0 ? 4 * elements : type == 1 ? 2 * elements : elements / 32 * format->bytes_per_32;
        if (bytes > size - input.pos() || !input.seek(input.pos() + bytes))
            return false;
    }
    return input.pos() == size;
}

bool content_speech::supported(const QString &extension) {
    return !content_video::media_demuxer(extension).isEmpty();
}

bool content_speech::valid_model(const QString &path) {
    return valid_weights(content_video::local_file(path));
}

bool content_speech::runtime_available() {
    return content_video::available() && !content_video::executable("whisper-cli").isEmpty();
}

bool content_speech::available(const QString &model) {
    return !model.isEmpty() && runtime_available() && valid_model(model);
}

bool content_speech::extract(const QString &path, const QString &model, const std::function<bool()> &cancelled,
                             QVector<segment> &out) {
    out.clear();
    const auto type = content_video::media_demuxer(QFileInfo(path).suffix());
    if (type.isEmpty() || !processing_budget::ready(cancelled))
        return false;
    const auto input = content_video::local_file(path);
    const auto weights = content_video::local_file(model);
    if (input.isEmpty() || !valid_weights(weights))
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
