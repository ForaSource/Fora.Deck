#ifdef _WIN32
#include <windows.h>

#include <algorithm>
#include <asyncinfo.h>
#include <cstring>
#include <QThread>
#include <roapi.h>
#include <robuffer.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>
#endif

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QProcess>
#include <QScopeGuard>

#include "ContentOcr.h"
#include "ContentWorker.h"
#include "ProcessingBudget.h"

namespace {
struct recognizer {
    QString program;
    QString version;
    QStringList arguments;
    bool windows_ocr = false;
    QStringList languages{};
};

#ifdef Q_OS_WIN
QString known_folder(const KNOWNFOLDERID &id) {
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &path)))
        return {};
    const auto folder = QDir::fromNativeSeparators(QString::fromWCharArray(path));
    CoTaskMemFree(path);
    return folder;
}

// MinGW provides core WinRT headers but no OCR projection. Declare the required ABI
// prefixes in SDK order, using the activation factory IDs from the Windows SDK.
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Wrappers::HStringReference;
struct win_buffer : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE capacity(UINT32 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE length(UINT32 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE set_length(UINT32) = 0;
};
struct buffer_factory : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE create(UINT32, win_buffer **) = 0;
};
struct bitmap_factory : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE copy(IInspectable *, IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE convert(IInspectable *, int, IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE convert_alpha(IInspectable *, int, int, IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE from_buffer(win_buffer *, int, int, int, IInspectable **) = 0;
};
struct language_factory : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE create(HSTRING, IInspectable **) = 0;
};
struct ocr_line : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE words(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE text(HSTRING *) = 0;
};
struct ocr_lines : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE at(UINT32, ocr_line **) = 0;
    virtual HRESULT STDMETHODCALLTYPE size(UINT32 *) = 0;
};
struct ocr_result : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE lines(ocr_lines **) = 0;
};
struct ocr_operation : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE set_completed(IInspectable *) = 0;
    virtual HRESULT STDMETHODCALLTYPE completed(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE result(ocr_result **) = 0;
};
struct ocr_engine : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE recognize(IInspectable *, ocr_operation **) = 0;
};
struct ocr_factory : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE maximum(UINT32 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE languages(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE supports(IInspectable *, boolean *) = 0;
    virtual HRESULT STDMETHODCALLTYPE create(IInspectable *, ocr_engine **) = 0;
};

template <typename T> ComPtr<T> factory(const wchar_t *name, const wchar_t *id) {
    ComPtr<T> result;
    IID iid{};
    if (SUCCEEDED(IIDFromString(id, &iid)))
        RoGetActivationFactory(HStringReference(name).Get(), iid, reinterpret_cast<void **>(result.GetAddressOf()));
    return result;
}

QString windows_text(const QImage &image, const std::function<bool()> &cancelled) {
    const auto init = RoInitialize(RO_INIT_MULTITHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE)
        return {};
    const auto cleanup = qScopeGuard([&] {
        if (SUCCEEDED(init))
            RoUninitialize();
    });
    const auto buffers =
        factory<buffer_factory>(L"Windows.Storage.Streams.Buffer", L"{71af914d-c10f-484b-bc50-14bc623b3a27}");
    const auto bitmaps =
        factory<bitmap_factory>(L"Windows.Graphics.Imaging.SoftwareBitmap", L"{df0385db-672f-4a9d-806e-c2442f343e86}");
    const auto languages =
        factory<language_factory>(L"Windows.Globalization.Language", L"{9b0252ac-0c27-44f8-b792-9793fb66c63e}");
    const auto engines =
        factory<ocr_factory>(L"Windows.Media.Ocr.OcrEngine", L"{5bffa85a-3384-3540-9940-699120d428a8}");
    if (!buffers || !bitmaps || !languages || !engines)
        return {};
    const UINT32 bytes = image.width() * image.height();
    ComPtr<win_buffer> buffer;
    ComPtr<Windows::Storage::Streams::IBufferByteAccess> access;
    BYTE *data = nullptr;
    if (FAILED(buffers->create(bytes, &buffer)) || FAILED(buffer->set_length(bytes)) || FAILED(buffer.As(&access)) ||
        FAILED(access->Buffer(&data)) || !data)
        return {};
    for (int y = 0; y < image.height(); ++y)
        std::memcpy(data + y * image.width(), image.constScanLine(y), image.width());
    ComPtr<IInspectable> bitmap;
    constexpr int gray8 = 62;
    if (FAILED(bitmaps->from_buffer(buffer.Get(), gray8, image.width(), image.height(), &bitmap)))
        return {};

    QString text = QStringLiteral("");
    bool ran = false;
    QElapsedTimer timer;
    timer.start();
    qint64 paused_ms = 0;
    for (const auto *tag : {L"en-US", L"ru-RU"}) {
        const auto before = timer.elapsed();
        if (!processing_budget::ready(cancelled))
            return {};
        paused_ms += timer.elapsed() - before;
        ComPtr<IInspectable> language;
        ComPtr<ocr_engine> reader;
        if (FAILED(languages->create(HStringReference(tag).Get(), &language)) ||
            FAILED(engines->create(language.Get(), &reader)) || !reader)
            continue;
        ComPtr<ocr_operation> operation;
        ComPtr<IAsyncInfo> info;
        if (cancelled() || FAILED(reader->recognize(bitmap.Get(), &operation)) || FAILED(operation.As(&info)))
            return {};
        AsyncStatus status{};
        while (SUCCEEDED(info->get_Status(&status)) && status == AsyncStatus::Started) {
            if (cancelled() || timer.elapsed() - paused_ms > 20000) {
                info->Cancel();
                return {};
            }
            QThread::msleep(10);
        }
        ComPtr<ocr_result> result;
        ComPtr<ocr_lines> lines;
        UINT32 count = 0;
        if (status != AsyncStatus::Completed || FAILED(operation->result(&result)) || FAILED(result->lines(&lines)) ||
            FAILED(lines->size(&count)) || count > 32768)
            return {};
        for (UINT32 i = 0; i < count; ++i) {
            ComPtr<ocr_line> line;
            HSTRING raw = nullptr;
            if (cancelled() || FAILED(lines->at(i, &line)) || FAILED(line->text(&raw)))
                return {};
            const auto release = qScopeGuard([&] { WindowsDeleteString(raw); });
            UINT32 length = 0;
            const auto *chars = WindowsGetStringRawBuffer(raw, &length);
            if (length > 65536 || text.size() + length > 1024 * 1024)
                return {};
            const auto value = QString::fromWCharArray(chars, length).trimmed();
            if (ran && std::none_of(value.cbegin(), value.cend(),
                                    [](QChar c) { return c.script() == QChar::Script_Cyrillic; }))
                continue;
            if (!text.isEmpty())
                text += '\n';
            text += value;
        }
        ran = true;
    }
    return ran ? text : QString();
}
#endif

recognizer detect() {
    recognizer missing_languages;
#ifdef Q_OS_WIN
    const auto windows = known_folder(FOLDERID_Windows);
    if (!windows.isEmpty()) {
        const auto languages = QDir(windows + "/OCR").entryList({"en-*", "ru-*"}, QDir::Dirs);
        if (!languages.isEmpty()) {
            QStringList codes;
            for (const auto &language : languages)
                codes.append(language.left(2).toLower());
            codes.removeDuplicates();
            return {{}, "windows-ocr-v1-" + languages.join('+'), {}, true, codes};
        }
        missing_languages.windows_ocr = QDir(windows + "/OCR").exists();
    }
    const auto programs = known_folder(FOLDERID_ProgramFiles);
    if (programs.isEmpty())
        return missing_languages;
    const auto program = programs + "/Tesseract-OCR/tesseract.exe";
    const QStringList directories = {programs + "/Tesseract-OCR/tessdata"};
#else
    const QString program = "/usr/bin/tesseract";
    const QStringList directories = {"/usr/share/tesseract-ocr/5/tessdata", "/usr/share/tesseract-ocr/4.00/tessdata",
                                     "/usr/share/tessdata", "/usr/share/tesseract/tessdata"};
#endif
    if (QFileInfo(program).isExecutable()) {
        missing_languages.program = program;
        for (const auto &directory : directories) {
            QStringList languages;
            for (const QString &lang : {QStringLiteral("rus"), QStringLiteral("eng")})
                if (QFileInfo(directory + '/' + lang + ".traineddata").isFile())
                    languages.append(lang);
            if (!languages.isEmpty()) {
                QStringList codes;
                for (const auto &lang : languages)
                    codes.append(lang == "rus" ? QStringLiteral("ru") : QStringLiteral("en"));
                return {program,
                        "tesseract-v1-" + languages.join('+'),
                        {"stdin", "stdout", "--tessdata-dir", directory, "-l", languages.join('+'), "--psm", "11"},
                        false,
                        codes};
            }
        }
    }
    return missing_languages;
}

const recognizer &backend() {
    static const auto selected = detect();
    return selected;
}

QImage pixels(const QString &path, const std::function<bool()> &cancelled) {
    QFile file(path);
    if (!QFileInfo(file).isFile() || file.size() <= 0 || file.size() > 64 * 1024 * 1024 ||
        !file.open(QIODevice::ReadOnly))
        return {};
    QImageReader reader(&file);
    reader.setDecideFormatFromContent(true);
    reader.setAutoTransform(true);
    if (!ContentWorker::supports_image(QString::fromLatin1(reader.format()).toLower()))
        return {};
    const auto size = reader.size();
    if (size.isEmpty() || qint64(size.width()) * size.height() > 40000000 || cancelled())
        return {};
    const auto source = reader.read();
    if (source.isNull() || cancelled())
        return {};
    // Enlarge small screen text while bounding the uncompressed input to 16 MiB.
    const auto target = (source.size() * 2).boundedTo(QSize(4096, 4096));
    QImage image(source.size().scaled(target, Qt::KeepAspectRatio), QImage::Format_Grayscale8);
    if (image.isNull())
        return {};
    image.fill(Qt::white);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(image.rect(), source);
    painter.end();
    return image;
}
}

bool content_ocr::available() {
    return !backend().version.isEmpty();
}

bool content_ocr::engine_present() {
    return backend().windows_ocr || !backend().program.isEmpty();
}

QStringList content_ocr::languages() {
    return backend().languages;
}

QString content_ocr::engine() {
    return backend().version;
}

QString content_ocr::extract(const QString &path, const std::function<bool()> &cancelled) {
    if (!available() || !processing_budget::ready(cancelled))
        return {};
    const auto &selected = backend();
    const auto image = pixels(path, cancelled);
    if (image.isNull() || cancelled())
        return {};
#ifdef Q_OS_WIN
    if (selected.windows_ocr)
        return windows_text(image, cancelled);
#endif
    // Generate a single PGM. Tesseract can otherwise interpret unknown input as a list of files.
    QByteArray data = "P5\n" + QByteArray::number(image.width()) + " " + QByteArray::number(image.height()) + "\n255\n";
    data.reserve(data.size() + image.width() * image.height());
    for (int y = 0; y < image.height(); ++y)
        data.append(reinterpret_cast<const char *>(image.constScanLine(y)), image.width());
    if (!processing_budget::ready(cancelled))
        return {};
    QProcess process;
    const auto directory = QFileInfo(selected.program).absolutePath();
    QProcessEnvironment environment;
    environment.insert("PATH", QDir::toNativeSeparators(directory));
    environment.insert("OMP_THREAD_LIMIT", QString::number(processing_budget::threads(2)));
    process.setProcessEnvironment(environment);
    process.setWorkingDirectory(directory);
    process.setStandardErrorFile(QProcess::nullDevice());
    QElapsedTimer timer;
    timer.start();
    process.start(selected.program, selected.arguments);
    const auto stop = qScopeGuard([&] {
        if (process.state() != QProcess::NotRunning) {
            process.kill();
            process.waitForFinished(2000);
        }
    });
    if (!process.waitForStarted(3000))
        return {};
    const processing_budget::ChildProcess child(process.processId());
    if (process.write(data) != data.size())
        return {};
    process.closeWriteChannel();
    do {
        process.waitForFinished(50);
        if (cancelled() || timer.elapsed() > 20000 || process.bytesAvailable() > 1024 * 1024)
            return {};
    } while (process.state() != QProcess::NotRunning);
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
        return {};
    const auto text = QString::fromUtf8(process.readAllStandardOutput()).trimmed();
    return text.isEmpty() ? QStringLiteral("") : text;
}
