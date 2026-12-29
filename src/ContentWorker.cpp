#ifdef FORADECK_ORT_LIBRARY
#define ORT_API_MANUAL_INIT
#include <onnxruntime_cxx_api.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QPainter>
#include <stdexcept>

#include "ContentModels.h"
#include "ContentWorker.h"
#include "ProcessingBudget.h"

namespace {
constexpr int side = 224;
constexpr int plane = side * side;

#ifdef FORADECK_ORT_LIBRARY
Ort::Env &environment() {
    // Bind only on first use, from the deployed runtime, never the model directory or PATH.
    static const auto loaded = [] {
        QLibrary library(ContentModels::library_path(FORADECK_ORT_LIBRARY));
        library.setLoadHints(QLibrary::PreventUnloadHint);
        auto get = reinterpret_cast<decltype(&OrtGetApiBase)>(library.resolve("OrtGetApiBase"));
        const auto *api = get ? get()->GetApi(ORT_API_VERSION) : nullptr;
        if (!api)
            throw std::runtime_error("Missing ONNX Runtime");
        Ort::InitApi(api);
        return true;
    }();
    Q_UNUSED(loaded)
    static Ort::Env env(ORT_LOGGING_LEVEL_FATAL, "Fora.Deck");
    return env;
}

QString checked_path(const QString &folder, const QString &file) {
    const auto path = QDir(folder).filePath(file);
    if (!ContentModels::verify(path))
        throw std::runtime_error("Invalid SigLIP model file");
    return path;
}

std::unique_ptr<Ort::Session> session(const QString &path) {
    auto &env = environment();
    Ort::SessionOptions options;
    // Keep the pool for the session's lifetime. Later budget changes pace work between inputs.
    options.SetIntraOpNumThreads(processing_budget::threads(4));
    options.SetInterOpNumThreads(1);
    options.AddConfigEntry("session.intra_op.allow_spinning", "0");
#ifdef Q_OS_WIN
    return std::make_unique<Ort::Session>(env, path.toStdWString().c_str(), options);
#else
    return std::make_unique<Ort::Session>(env, QFile::encodeName(path).constData(), options);
#endif
}

template <class T, size_t N>
QVector<float> encode(Ort::Session &encoder, const char *name, T *values, size_t count,
                      const std::array<int64_t, N> &shape) {
    auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    auto input = Ort::Value::CreateTensor<T>(memory, values, count, shape.data(), shape.size());
    const char *output = "pooler_output";
    auto results = encoder.Run(Ort::RunOptions{nullptr}, &name, &input, 1, &output, 1);
    const auto info = results.front().GetTensorTypeAndShapeInfo();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
        info.GetElementCount() != ContentWorker::dimensions)
        throw std::runtime_error("Unexpected embedding shape");
    const auto *p = results.front().template GetTensorData<float>();
    QVector<float> vector(p, p + ContentWorker::dimensions);
    const auto norm = std::sqrt(std::inner_product(vector.cbegin(), vector.cend(), vector.cbegin(), 0.0));
    if (!std::isfinite(norm) || norm <= 0)
        throw std::runtime_error("Invalid embedding");
    for (auto &value : vector)
        value = static_cast<float>(value / norm);
    return vector;
}

// The pinned Gemma vocabulary uses explicit, ordered BPE pairs and UTF-8 byte fallback.
class Tokenizer {
    QHash<QString, int> vocabulary;
    struct merge {
        int rank;
        int id;
    };
    QHash<QPair<int, int>, merge> merges;

public:
    explicit Tokenizer(const QString &path) {
        QFile input(path);
        if (!input.open(QIODevice::ReadOnly))
            throw std::runtime_error("Cannot open tokenizer");
        const auto model = QJsonDocument::fromJson(input.readAll()).object().value("model").toObject();
        const auto words = model.value("vocab").toObject();
        vocabulary.reserve(words.size());
        for (auto it = words.constBegin(); it != words.constEnd(); ++it)
            vocabulary.insert(it.key(), it.value().toInt());
        const auto rules = model.value("merges").toArray();
        merges.reserve(rules.size());
        int rank = 0;
        for (const auto &rule : rules) {
            const auto pair = rule.toArray();
            const auto a = pair.at(0).toString();
            const auto b = pair.at(1).toString();
            merges.insert({vocabulary.value(a), vocabulary.value(b)}, merge{rank++, vocabulary.value(a + b)});
        }
        if (vocabulary.value("<eos>") != 1 || merges.isEmpty())
            throw std::runtime_error("Invalid tokenizer");
    }

    std::array<int64_t, 64> tokens(const QString &phrase) const {
        QVector<int> parts;
        const auto text = phrase.left(512).simplified().toLower().replace(' ', QChar(0x2581));
        for (char32_t code : text.toUcs4()) {
            const auto symbol = QString::fromUcs4(&code, 1);
            const auto id = vocabulary.value(symbol, -1);
            if (id >= 0)
                parts.append(id);
            else
                for (unsigned char byte : symbol.toUtf8()) {
                    const auto hex = QString::number(byte, 16).rightJustified(2, '0').toUpper();
                    parts.append(vocabulary.value("<0x" + hex + ">", 3));
                }
        }
        while (parts.size() > 1) {
            auto best = merges.cend();
            qsizetype position = 0;
            for (qsizetype i = 1; i < parts.size(); ++i) {
                const auto found = merges.constFind({parts[i - 1], parts[i]});
                if (found != merges.cend() && (best == merges.cend() || found->rank < best->rank)) {
                    best = found;
                    position = i;
                }
            }
            if (best == merges.cend())
                break;
            parts[position - 1] = best->id;
            parts.removeAt(position);
        }
        std::array<int64_t, 64> result{};
        const auto count = qMin<qsizetype>(63, parts.size());
        std::copy_n(parts.cbegin(), count, result.begin());
        result[count] = 1;
        return result;
    }
};
#endif
}

struct ContentWorker::implementation {
    QString directory;
#ifdef FORADECK_ORT_LIBRARY
    std::unique_ptr<Ort::Session> visual;
    std::unique_ptr<Ort::Session> language;
    std::unique_ptr<Tokenizer> tokenizer;
#endif
};

ContentWorker::ContentWorker(const QString &directory) : data(std::make_unique<implementation>()) {
    data->directory = directory;
}
ContentWorker::~ContentWorker() = default;

bool ContentWorker::available() {
#ifdef FORADECK_ORT_LIBRARY
    return QFileInfo(ContentModels::library_path(FORADECK_ORT_LIBRARY)).isFile();
#else
    return false;
#endif
}

bool ContentWorker::runtime_ready() {
#ifdef FORADECK_ORT_LIBRARY
    if (available()) {
        try {
            environment();
            return true;
        } catch (const std::exception &) {
            return false;
        }
    }
#endif
    return false;
}

bool ContentWorker::supports_image(const QString &format) {
    static const QStringList types = {"jpg", "jpeg", "jpe",  "png",  "webp", "bmp",
                                      "gif", "tif",  "tiff", "heic", "heif", "avif"};
    return types.contains(format);
}

namespace {
QVector<float> image_pixels(QImage original) {
    if (original.isNull())
        return {};
    if (original.hasAlphaChannel()) {
        QImage white(original.size(), QImage::Format_RGB32);
        white.fill(Qt::white);
        QPainter painter(&white);
        painter.drawImage(0, 0, original);
        painter.end();
        original = std::move(white);
    }
    const auto image = original.scaled(side, side, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                           .convertToFormat(QImage::Format_RGB888);
    if (image.isNull())
        return {};
    QVector<float> values(plane * 3);
    for (int y = 0; y < side; ++y) {
        const auto *row = image.constScanLine(y);
        for (int x = 0; x < side; ++x)
            for (int c = 0; c < 3; ++c)
                values[c * plane + y * side + x] = row[3 * x + c] / 127.5f - 1.0f;
    }
    return values;
}
}

QImage ContentWorker::read_image(const QString &path, const int maximum_side) {
    return read_image(path, maximum_side, {});
}

QImage ContentWorker::read_image(const QString &path, const int maximum_side, const std::function<bool()> &cancelled) {
    if (cancelled && cancelled())
        return {};
    QFile file(path);
    return QFileInfo(file).isFile() && file.open(QIODevice::ReadOnly) ? read_image(file, maximum_side, cancelled)
                                                                      : QImage{};
}

QImage ContentWorker::read_image(QFile &file, const int maximum_side) {
    return read_image(file, maximum_side, {});
}

QImage ContentWorker::read_image(QFile &file, const int maximum_side, const std::function<bool()> &cancelled) {
    if ((cancelled && cancelled()) || !file.isReadable() || file.pos() != 0 || file.size() <= 0 ||
        file.size() > 64 * 1024 * 1024)
        return {};
    QImageReader reader(&file);
    reader.setDecideFormatFromContent(true);
    reader.setAutoTransform(true);
    const auto format = reader.format().toLower();
    if (!supports_image(QString::fromLatin1(format)))
        return {};
    const auto size = reader.size();
    if (size.isEmpty() || qint64(size.width()) * size.height() > 40000000)
        return {};
    if (maximum_side > 0 && qMax(size.width(), size.height()) > maximum_side)
        reader.setScaledSize(size.scaled(maximum_side, maximum_side, Qt::KeepAspectRatio).expandedTo({1, 1}));
    return cancelled && cancelled() ? QImage{} : reader.read();
}

QVector<float> ContentWorker::pixels(const QString &path) {
    return image_pixels(read_image(path));
}

QVector<float> ContentWorker::image(const QString &path) {
    return encode_image(pixels(path));
}

QVector<float> ContentWorker::frame(const QImage &image) {
    return encode_image(image_pixels(image));
}

QVector<float> ContentWorker::encode_image(QVector<float> values) {
#ifdef FORADECK_ORT_LIBRARY
    if (values.isEmpty())
        return {};
    if (!data->visual)
        data->visual = session(checked_path(data->directory, "vision_model.onnx"));
    return encode(*data->visual, "pixel_values", values.data(), values.size(),
                  std::array<int64_t, 4>{1, 3, side, side});
#else
    Q_UNUSED(values)
    return {};
#endif
}

QVector<float> ContentWorker::text(const QString &phrase) {
#ifdef FORADECK_ORT_LIBRARY
    if (phrase.trimmed().isEmpty())
        return {};
    if (!data->tokenizer)
        data->tokenizer = std::make_unique<Tokenizer>(checked_path(data->directory, "tokenizer.json"));
    if (!data->language)
        data->language = session(checked_path(data->directory, "text_model.onnx"));
    auto ids = data->tokenizer->tokens(phrase);
    return encode(*data->language, "input_ids", ids.data(), ids.size(), std::array<int64_t, 2>{1, 64});
#else
    Q_UNUSED(phrase)
    return {};
#endif
}
