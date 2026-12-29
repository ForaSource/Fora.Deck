#include <algorithm>
#include <array>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>
#include <QStorageInfo>
#include <QtConcurrent/QtConcurrentRun>

#include "ContentModels.h"

namespace {
struct model_file {
    const char *name;
    qint64 size;
    const char *sha256;
};

// SigLIP 2 Base 224 FP32, Apache-2.0. Preprocessing is fixed in ContentWorker.
constexpr auto source = "https://huggingface.co/onnx-community/siglip2-base-patch16-224-ONNX/resolve/"
                        "dedd1e35000301332db9d8d769b3c0f9d5af72ad/";
constexpr std::array files{
    model_file{"tokenizer.json", 34363039, "cb9140fae3ac5122c972d37adf83e1248471a38147ad76f8215c8872c6fd8322"},
    model_file{"vision_model.onnx", 371807752, "c0573e3f4140c3a7c4e9cc5912bd6b26a033b46a6a8e8af26cbea262b163bcad"},
    model_file{"text_model.onnx", 1129469657, "baf12d941beabafafb14f7b4adb38dc15be18681b964a84410ec53d9d65e6293"}};

bool matches(const QFileInfo &info, const model_file &file) {
    return info.fileName() == QLatin1String(file.name) && !info.isSymLink() && info.isFile() &&
           info.size() == file.size;
}
}

struct ContentModels::transfer {
    QSaveFile output;
    QCryptographicHash hash{QCryptographicHash::Sha256};
    QElapsedTimer timer;
    QNetworkReply *reply = nullptr;
    QFutureWatcher<bool> *verification = nullptr;
    size_t index = 0;
    qint64 bytes = 0;
};

ContentModels::ContentModels(const QString &profile, QObject *parent)
    : QObject(parent), folder(QDir(profile).filePath("smart-search/siglip2-224-dedd1e35")) {
}

ContentModels::~ContentModels() {
    if (active && active->reply)
        active->reply->disconnect(this);
}

QString ContentModels::library_path(const QString &name) {
    const QDir application(QCoreApplication::applicationDirPath());
#ifdef FORADECK_ORT_DIRECTORY
    const auto installed = application.filePath(FORADECK_ORT_DIRECTORY "/" + name);
    if (QFileInfo::exists(installed))
        return installed;
#endif
    return application.filePath(name);
}

qint64 ContentModels::download_bytes() {
    qint64 size = 0;
    for (const auto &file : files)
        size += file.size;
    return size;
}

qint64 ContentModels::received() const {
    return active ? active->bytes : 0;
}

bool ContentModels::installed() const {
    return !invalid && std::ranges::all_of(
                           files, [&](const auto &file) { return matches(QFileInfo(folder + '/' + file.name), file); });
}

void ContentModels::report_invalid() {
    invalid = true;
    failure = tr("Model verification failed. Please download it again.");
    emit progress();
}

bool ContentModels::has_files() const {
    return std::ranges::any_of(files, [&](const auto &file) { return QFileInfo::exists(folder + '/' + file.name); });
}

bool ContentModels::verify(const QString &path) {
    const QFileInfo info(path);
    for (const auto &file : files) {
        if (!matches(info, file))
            continue;
        QFile input(path);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        return input.open(QIODevice::ReadOnly) && hash.addData(&input) && hash.result().toHex() == file.sha256;
    }
    return false;
}

void ContentModels::install() {
    if (active)
        return;
    qint64 needed = 64 * 1024 * 1024;
    for (const auto &file : files)
        if (!matches(QFileInfo(folder + '/' + file.name), file))
            needed += file.size;
    if (!QDir().mkpath(folder) || QStorageInfo(folder).bytesAvailable() < needed) {
        finish(tr("Cannot create the model folder or there is not enough free space."));
        return;
    }
    failure.clear();
    if (!network)
        network = new QNetworkAccessManager(this);
    active = std::make_unique<transfer>();
    active->timer.start();
    next_file();
    emit progress();
}

void ContentModels::next_file() {
    if (active->index == files.size()) {
        invalid = false;
        finish({});
        emit changed();
        return;
    }
    const auto &file = files[active->index];
    const auto path = folder + '/' + file.name;
    if (!matches(QFileInfo(path), file)) {
        fetch();
        return;
    }
    // Retry an interrupted install without transferring already verified encoders again.
    auto *watcher = new QFutureWatcher<bool>(this);
    active->verification = watcher;
    connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher] {
        watcher->deleteLater();
        if (!active || active->verification != watcher)
            return;
        active->verification = nullptr;
        if (watcher->result()) {
            active->bytes += files[active->index++].size;
            next_file();
            emit progress();
        } else
            fetch();
    });
    watcher->setFuture(QtConcurrent::run([path] { return verify(path); }));
}

void ContentModels::fetch() {
    const auto &file = files[active->index];
    auto &output = active->output;
    if (!output.isOpen()) {
        output.setFileName(folder + '/' + file.name);
        if (!output.open(QIODevice::WriteOnly)) {
            finish(tr("Cannot write the model files."));
            return;
        }
        active->hash.reset();
    }
    // Keep requests small enough for proxies that buffer a whole response before forwarding it.
    const auto start = output.pos();
    const auto end = qMin(file.size, start + 16 * 1024 * 1024) - 1;
    QString url = QString::fromLatin1(source);
    if (active->index != 0)
        url += "onnx/";
    url += QString::fromLatin1(file.name);
    QNetworkRequest request{QUrl(url + "?download=true&offset=" + QString::number(start))};
    request.setRawHeader("Range", "bytes=" + QByteArray::number(start) + '-' + QByteArray::number(end));
    request.setRawHeader("Accept-Encoding", "identity");
    request.setTransferTimeout(120000);
    request.setMaximumRedirectsAllowed(5);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    auto *reply = network->get(request);
    active->reply = reply;
    reply->setReadBufferSize(1024 * 1024);
    const auto drain = [this, reply, start, end, size = file.size] {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto limit = status == 200 && !start ? size : end + 1;
        if (status != 206 && (status != 200 || start)) {
            reply->readAll();
            return;
        }
        const auto chunk = reply->readAll();
        if (active->output.pos() + chunk.size() > limit || active->output.write(chunk) != chunk.size()) {
            finish(tr("Could not save the model. Check the disk space and try again."));
            return;
        }
        active->hash.addData(chunk);
        active->bytes += chunk.size();
        if (active->timer.elapsed() >= 200) {
            active->timer.restart();
            emit progress();
        }
    };
    connect(reply, &QNetworkReply::readyRead, this, drain);
    connect(reply, &QNetworkReply::finished, this, [this, reply, drain, start, end] {
        drain();
        if (!active || active->reply != reply)
            return;
        const auto &item = files[active->index];
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto pos = active->output.pos();
        const bool valid = (status == 206 && pos == end + 1) || (status == 200 && start == 0 && pos == item.size);
        if (reply->error() != QNetworkReply::NoError || !valid) {
            finish(tr("Model download failed. Check your connection and try again."));
            return;
        }
        reply->deleteLater();
        active->reply = nullptr;
        if (pos == item.size) {
            // Every file is immutable in this revision. A cancelled replacement cannot damage a working set.
            if (active->hash.result().toHex() != item.sha256 || !active->output.commit()) {
                finish(tr("Model verification failed. Please download it again."));
                return;
            }
            ++active->index;
            next_file();
        } else
            fetch();
    });
}

void ContentModels::finish(const QString &error) {
    if (active && active->reply) {
        auto *reply = active->reply;
        reply->disconnect(this);
        if (reply->isRunning())
            reply->abort();
        reply->deleteLater();
    }
    active.reset();
    failure = error;
    emit progress();
}

void ContentModels::cancel() {
    finish({});
}

void ContentModels::remove() {
    cancel();
    invalid = false;
    for (const auto &file : files) {
        QFile local(folder + '/' + file.name);
        if (local.exists() && !local.remove())
            failure = tr("Some model files could not be removed.");
    }
    emit changed();
    emit progress();
}
