#include <algorithm>
#include <atomic>
#include <limits>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QtConcurrent/QtConcurrentRun>
#include <QUuid>
#include <tuple>

#include "ContentModels.h"
#include "ContentSpeech.h"
#include "ContentWorker.h"
#include "ProcessingBudget.h"

namespace {
using namespace model_catalog;
using stop_flag = std::shared_ptr<std::atomic_bool>;
QString key(model_task task) {
    switch (task) {
    case model_task::visuals:
        return "visuals";
    case model_task::speech:
        return "speech";
    case model_task::text:
        return "text";
    case model_task::speakers:
        return "speakers";
    }
    return {};
}

bool link(const QFileInfo &info) {
#ifdef Q_OS_WIN
    if (info.isJunction())
        return true;
#endif
    return info.isSymLink();
}

bool directory_safe(const QString &path) {
    const QFileInfo dir(path);
    return !link(dir) && (!dir.exists() || dir.isDir());
}

bool ordinary(const QFileInfo &info) {
    return !link(info) && info.isFile() && directory_safe(info.absolutePath());
}

bool matches(const QFileInfo &info, const artifact &file) {
    return info.fileName() == file.name && ordinary(info) && info.size() == file.bytes;
}

bool verified(const QString &path, const artifact &file, const std::function<bool()> &cancelled = {}) {
    if (!matches(QFileInfo(path), file))
        return false;
    QFile source(path);
    if (!source.open(QIODevice::ReadOnly))
        return false;
    QCryptographicHash digest(QCryptographicHash::Sha256);
    qint64 left = file.bytes;
    while (left > 0) {
        if (cancelled && cancelled())
            return false;
        const auto data = source.read(qMin<qint64>(left, 1024 * 1024));
        if (data.isEmpty())
            return false;
        digest.addData(data);
        left -= data.size();
    }
    return source.atEnd() && source.error() == QFileDevice::NoError && digest.result().toHex() == file.sha256;
}

QString staging(const QString &root, const QString &id) {
    return root + "/pending-" + id;
}

bool supported(const pack &model, const QString &directory) {
    if (model.task == model_task::speech) {
        const auto &file = model.files.first();
        const auto path = directory + '/' + file.name;
        return verified(path, file) && content_speech::valid_model(path);
    }
    if (model.task != model_task::visuals)
        return false;
    // Check both encoders and the tokenizer before publishing the installation. No profile data is used.
    QImage neutral(224, 224, QImage::Format_RGB32);
    neutral.fill(Qt::gray);
    ContentWorker worker(directory);
    return worker.text(QStringLiteral("image")).size() == ContentWorker::dimensions &&
           worker.frame(neutral).size() == ContentWorker::dimensions;
}

// Only the built-in manifest describes executable dependencies, file names and remote objects.
bool valid(const pack &model) {
    static const QRegularExpression id("^[a-z0-9][a-z0-9-]{0,80}$");
    static const QRegularExpression digest("^[0-9a-f]{64}$");
    static const QRegularExpression revision("^[0-9a-f]{40}$");
    if (!id.match(model.id).hasMatch() || !revision.match(model.revision).hasMatch() || model.files.isEmpty() ||
        model.bytes() <= 0 || !model.source.endsWith("/resolve/"))
        return false;
    QSet<QString> names;
    for (const auto &file : model.files) {
        if (file.name.isEmpty() || file.name.startsWith('.') || file.name.contains('/') || file.name.contains('\\') ||
            file.name.contains(':') || file.path.contains("..") || file.path.contains('?') ||
            !allowed_url(QUrl(model.source + model.revision + '/' + file.path)) ||
            names.contains(file.name.toCaseFolded()) || !digest.match(QString::fromLatin1(file.sha256)).hasMatch())
            return false;
        names.insert(file.name.toCaseFolded());
    }
    return true;
}

bool strong_etag(const QByteArray &tag) {
    return tag.size() > 2 && tag.size() <= 256 && tag.startsWith('"') && tag.endsWith('"') && !tag.contains('\n') &&
           !tag.contains('\r') && !tag.mid(1, tag.size() - 2).contains('"');
}
}

struct ContentModels::selection {
    QJsonObject folders;
    QJsonObject selected;
    QString external;
    bool readable = true;
};

struct ContentModels::transfer {
    pack model;
    bool download = false;
    QString directory;
    QString message;
    QSaveFile output;
    QCryptographicHash hash{QCryptographicHash::Sha256};
    QElapsedTimer timer;
    QNetworkReply *reply = nullptr;
    stop_flag cancelled = std::make_shared<std::atomic_bool>(false);
    QByteArray tag;
    qsizetype index = 0;
    qint64 bytes = 0;
    qint64 streamed = 0;
};

ContentModels::ContentModels(const QString &directory, QObject *parent)
    : QObject(parent), choices(std::make_unique<selection>()), profile(QDir(directory).absolutePath()),
      entries(packages()), check_engine(supported), root(QDir(profile).filePath("smart-search")) {
    // Older profiles kept only the visual directory and a user-selected Whisper path.
    choices->external = QSettings(QDir(profile).filePath("settings.ini"), QSettings::IniFormat)
                            .value("content/speech_model")
                            .toString();
    if (!QFileInfo(choices->external).isAbsolute())
        choices->external.clear();
    const auto path = root + "/selection-v1.json";
    QFile state(path);
    if (!directory_safe(root)) {
        choices->readable = false;
    } else if (state.exists() || link(QFileInfo(path))) {
        choices->readable = ordinary(QFileInfo(path)) && state.size() <= 65536 && state.open(QIODevice::ReadOnly);
        const auto data = choices->readable ? QJsonDocument::fromJson(state.readAll()).object() : QJsonObject{};
        choices->readable = data.value("version").toInt() == 1 && data.value("folders").isObject() &&
                            data.value("selected").isObject() && data.value("external").isString();
        if (choices->readable) {
            choices->folders = data.value("folders").toObject();
            choices->selected = data.value("selected").toObject();
            choices->external = data.value("external").toString();
            if (!choices->external.isEmpty() && !QFileInfo(choices->external).isAbsolute())
                choices->external.clear();
        }
    }
    if (!choices->readable) {
        choices->external.clear();
        failure = tr("Cannot read the model selection. Check the profile folder.");
    }
    folder = package_folder(legacy_vision);
}

ContentModels::~ContentModels() {
    if (active) {
        active->cancelled->store(true);
        if (active->reply) {
            active->reply->disconnect(this);
            active->reply->abort();
        }
    }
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
    return packages().first().bytes();
}

bool ContentModels::verify(const QString &path) {
    const auto catalog = packages();
    const auto &image = catalog.first();
    for (const auto &file : image.files)
        if (QFileInfo(path).fileName() == file.name)
            return verified(path, file);
    return false;
}

bool ContentModels::verify_speech(const QString &id, const QString &path, const std::function<bool()> &cancelled) {
    // Recheck downloaded weights on the serial background worker. A new file version must not
    // inherit the verdict for a previous one, even if its length and modification time match.
    const auto identity = [&] {
        const QFileInfo info(path);
        return std::tuple{id, path, info.size(), info.lastModified(), info.metadataChangeTime()};
    };
    static thread_local decltype(identity()) checked;
    const auto stamp = identity();
    if (checked == stamp && std::get<4>(stamp).isValid() && ordinary(QFileInfo(path)))
        return true;
    const auto catalog = packages();
    const auto model = std::ranges::find(catalog, id, &pack::id);
    if (model == catalog.cend() || model->task != model_task::speech ||
        !verified(path, model->files.first(), cancelled) || identity() != stamp)
        return false;
    checked = stamp;
    return true;
}

const pack *ContentModels::find(const QString &id) const {
    const auto entry = std::ranges::find(entries, id, &pack::id);
    return entry == entries.cend() ? nullptr : &*entry;
}

QString ContentModels::package_folder(const QString &id) const {
    const auto generation = choices->folders.value(id).toString();
    if (generation.isEmpty())
        return id == legacy_vision ? root + '/' + id : QString{};
    static const QRegularExpression format("^[0-9a-f]{32}$");
    if (!format.match(generation).hasMatch() || !find(id))
        return {};
    return root + '/' + id + '-' + generation;
}

bool ContentModels::installed(const QString &id) const {
    const auto *model = find(id);
    const auto path = package_folder(id);
    return choices->readable && model && !invalid.contains(id) && !path.isEmpty() && directory_safe(root) &&
           std::ranges::all_of(model->files,
                               [&](const auto &item) { return matches(QFileInfo(path + '/' + item.name), item); });
}

QString ContentModels::selected(model_task task) const {
    const auto role = key(task);
    const auto id =
        choices->selected.value(role).toString(task == model_task::visuals ? QString(legacy_vision) : QString{});
    const auto *model = find(id);
    if (!model || model->task != task || !installed(id))
        return {};
    return id;
}

QString ContentModels::active_directory(model_task task) const {
    const auto id = selected(task);
    return id.isEmpty() ? QString{} : package_folder(id);
}

QString ContentModels::external_speech() const {
    return choices->external;
}

QString ContentModels::speech_model() const {
    if (!choices->external.isEmpty())
        return choices->external;
    const auto id = selected(model_task::speech);
    const auto *entry = find(id);
    return entry ? package_folder(id) + '/' + entry->files.first().name : QString{};
}

bool ContentModels::installed() const {
    return !selected(model_task::visuals).isEmpty();
}
bool ContentModels::has_files() const {
    return stored_bytes(legacy_vision) > 0;
}

qint64 ContentModels::stored_bytes(const QString &id) const {
    const auto *model = find(id);
    if (!model || !directory_safe(root))
        return 0;
    qint64 result = 0;
    for (const auto &directory : {package_folder(id), staging(root, id)}) {
        if (directory.isEmpty() || !directory_safe(directory))
            continue;
        for (const auto &file : model->files) {
            const QFileInfo candidate(directory + '/' + file.name);
            if (ordinary(candidate) && candidate.size() > 0 &&
                result <= std::numeric_limits<qint64>::max() - candidate.size())
                result += candidate.size();
        }
    }
    return result;
}

void ContentModels::report_invalid(model_task task) {
    const auto id =
        choices->selected.value(key(task)).toString(task == model_task::visuals ? QString(legacy_vision) : QString{});
    if (id.isEmpty())
        return;
    invalid.insert(id);
    failure = tr("Model verification failed. Please download it again.");
    emit progress();
}

qint64 ContentModels::received() const {
    return active ? active->bytes : 0;
}
qint64 ContentModels::transferred() const {
    return active ? active->streamed : 0;
}
qint64 ContentModels::transfer_size() const {
    return active ? qMax<qint64>(0, active->model.bytes()) : 0;
}
QString ContentModels::transfer_id() const {
    return active ? active->model.id : QString{};
}
QString ContentModels::status() const {
    if (retiring)
        return tr("Waiting for active searches to finish…");
    return active ? active->message : QString{};
}
bool ContentModels::downloading() const {
    return active && active->download;
}
void ContentModels::install() {
    download(legacy_vision);
}
void ContentModels::download(const QString &id) {
    begin(id, true);
}
void ContentModels::use(const QString &id) {
    begin(id, false);
}
void ContentModels::remove() {
    remove_pack(legacy_vision);
}

bool ContentModels::publish(const selection &next) {
    const auto dest = root + "/selection-v1.json";
    if (!choices->readable || !directory_safe(root) || !QDir().mkpath(root) || link(QFileInfo(dest)))
        return false;
    QSaveFile file(dest);
    const QJsonObject manifest{
        {"version", 1}, {"folders", next.folders}, {"selected", next.selected}, {"external", next.external}};
    const auto data = QJsonDocument(manifest).toJson(QJsonDocument::Compact);
    if (data.size() > 65536 || !file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
        return false;
    *choices = next;
    const auto id = next.selected.value("visuals").toString(legacy_vision);
    folder = package_folder(id.isEmpty() ? QString(legacy_vision) : id);
    return true;
}

void ContentModels::begin(const QString &id, bool download) {
    if (busy())
        return;
    const auto *model = find(id);
    if (!model || !valid(*model) || !choices->readable || !directory_safe(root)) {
        finish(tr("Cannot read the model selection. Check the profile folder."));
        return;
    }
    const auto directory = download ? staging(root, id) : package_folder(id);
    if (directory.isEmpty() || !directory_safe(directory) ||
        (download && (!QDir().mkpath(directory) ||
                      (id == legacy_vision && !QFileInfo::exists(folder) && !QDir().mkpath(folder))))) {
        finish(tr("Cannot create the model folder or there is not enough free space."));
        return;
    }
    failure.clear();
    active = std::make_shared<transfer>();
    active->directory = directory;
    active->model = *model;
    active->download = download;
    active->message = tr("Checking this computer…");
    active->timer.start();
    auto *watcher = new QFutureWatcher<machine>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, op = active] {
        watcher->deleteLater();
        if (active != op)
            return;
        const auto suitability = assess(op->model, watcher->result(), !op->download);
        if (!suitability.compatible) {
            finish(suitability.explanation);
            return;
        }
        next_file();
    });
    watcher->setFuture(
        QtConcurrent::run([inspect = inspect_machine, directory = profile] { return inspect(directory); }));
    emit progress();
}

void ContentModels::next_file() {
    if (active->index == active->model.files.size()) {
        verify_package();
        return;
    }
    const auto &file = active->model.files.at(active->index);
    const auto dest = active->directory + '/' + file.name;
    const auto previous = package_folder(active->model.id);
    const auto candidate = previous.isEmpty() ? QString{} : previous + '/' + file.name;
    active->message = tr("Checking %1…").arg(file.name);
    auto *watcher = new QFutureWatcher<bool>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, op = active] {
        watcher->deleteLater();
        if (active != op)
            return;
        if (watcher->result()) {
            op->bytes += op->model.files.at(op->index++).bytes;
            next_file();
        } else if (op->download) {
            fetch();
        } else {
            invalid.insert(op->model.id);
            finish(tr("Model verification failed. Please download it again."));
        }
    });
    // The staging directory contains only complete files. Reuse an old partial installation
    // without modifying it or trusting a cached length as proof of identity.
    watcher->setFuture(QtConcurrent::run([dest, candidate, file, stop = active->cancelled] {
        const auto stopped = [&] { return stop->load(); };
        if (verified(dest, file, stopped))
            return true;
        if (candidate.isEmpty() || candidate == dest || stop->load() || !verified(candidate, file, stopped))
            return false;
        QFile input(candidate);
        QSaveFile out(dest);
        if (!input.open(QIODevice::ReadOnly) || !directory_safe(QFileInfo(dest).absolutePath()) ||
            link(QFileInfo(dest)) || !out.open(QIODevice::WriteOnly))
            return false;
        QCryptographicHash hash(QCryptographicHash::Sha256);
        qint64 left = file.bytes;
        while (left > 0 && !stop->load()) {
            const auto buffer = input.read(qMin<qint64>(left, 1024 * 1024));
            if (buffer.isEmpty() || out.write(buffer) != buffer.size())
                return false;
            hash.addData(buffer);
            left -= buffer.size();
        }
        if (stop->load() || left || !input.atEnd() || hash.result().toHex() != file.sha256 || !out.flush())
            return false;
        out.setFileTime(QFileInfo(input).lastModified(), QFileDevice::FileModificationTime);
        return !stop->load() && out.commit();
    }));
    emit progress();
}

void ContentModels::fetch() {
    const auto op = active;
    const auto &file = op->model.files.at(op->index);
    auto &output = op->output;
    if (!output.isOpen()) {
        const auto dest = op->directory + '/' + file.name;
        output.setFileName(dest);
        if (!directory_safe(root) || !directory_safe(op->directory) || link(QFileInfo(dest)) ||
            !output.open(QIODevice::WriteOnly)) {
            finish(tr("Cannot write the model files."));
            return;
        }
        op->hash.reset();
        op->tag.clear();
    }
    const auto start = output.pos();
    const auto end = qMin(file.bytes, start + 16 * 1024 * 1024) - 1;
    const auto address = op->model.source + op->model.revision + '/' + file.path;
    QNetworkRequest request(QUrl(address + "?download=true&offset=" + QString::number(start)));
    request.setRawHeader("Range", "bytes=" + QByteArray::number(start) + '-' + QByteArray::number(end));
    if (start)
        request.setRawHeader("If-Range", op->tag);
    request.setRawHeader("Accept-Encoding", "identity");
    request.setTransferTimeout(120000);
    request.setMaximumRedirectsAllowed(5);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    if (!network)
        network = new QNetworkAccessManager(this);
    auto *reply = network->get(request);
    op->reply = reply;
    op->message = tr("Downloading %1…").arg(file.name);
    reply->setReadBufferSize(1024 * 1024);
    connect(reply, &QNetworkReply::redirected, this, [this, reply](const QUrl &to) {
        if (!active || active->reply != reply)
            return;
        if (!allowed_url(reply->url().resolved(to))) {
            finish(tr("The model source redirected to an untrusted address."));
            return;
        }
        reply->redirectAllowed();
    });
    const auto drain = [this, reply, start, end, size = file.bytes] {
        if (!active || active->reply != reply)
            return;
        const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto range = status == 206 && valid_range(reply->rawHeader("Content-Range"), start, end, size);
        const auto full = status == 200 && !start;
        const auto encoding = reply->rawHeader("Content-Encoding").toLower();
        const auto etag = reply->rawHeader("ETag");
        if ((!range && !full) || !allowed_url(reply->url()) || (!encoding.isEmpty() && encoding != "identity") ||
            (start && (!strong_etag(etag) || active->tag != etag)) || (range && end + 1 < size && !strong_etag(etag))) {
            finish(tr("Model download failed. Check your connection and try again."));
            return;
        }
        const auto limit = full ? size : end + 1;
        if (reply->hasRawHeader("Content-Length")) {
            bool valid = false;
            const auto length = reply->rawHeader("Content-Length").toLongLong(&valid);
            if (!valid || length != limit - start) {
                finish(tr("Model verification failed. Please download it again."));
                return;
            }
        }
        while (reply->bytesAvailable() > 0) {
            const auto chunk = reply->read(1024 * 1024);
            if (chunk.isEmpty() || chunk.size() > limit - active->output.pos() ||
                active->output.write(chunk) != chunk.size()) {
                finish(tr("Could not save the model. Check the disk space and try again."));
                return;
            }
            active->hash.addData(chunk);
            active->bytes += chunk.size();
            active->streamed += chunk.size();
        }
        if (active->timer.elapsed() >= 200) {
            active->timer.restart();
            emit progress();
        }
    };
    connect(reply, &QNetworkReply::readyRead, this, drain);
    connect(reply, &QNetworkReply::finished, this, [this, reply, drain, op, start, end] {
        if (active != op || op->reply != reply)
            return;
        if (reply->error() != QNetworkReply::NoError) {
            finish(tr("Model download failed. Check your connection and try again."));
            return;
        }
        drain();
        if (active != op || op->reply != reply)
            return;
        const auto &item = op->model.files.at(op->index);
        const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto pos = op->output.pos();
        if ((status == 206 && pos != end + 1) || (status == 200 && (start || pos != item.bytes))) {
            finish(tr("Model download failed. Check your connection and try again."));
            return;
        }
        op->tag = reply->rawHeader("ETag");
        reply->deleteLater();
        op->reply = nullptr;
        if (pos != item.bytes) {
            fetch();
            return;
        }
        if (op->hash.result().toHex() != item.sha256 || !op->output.commit()) {
            finish(tr("Model verification failed. Please download it again."));
            return;
        }
        ++op->index;
        next_file();
    });
    emit progress();
}

void ContentModels::verify_package() {
    auto *watcher = new QFutureWatcher<bool>(this);
    active->message = tr("Checking compatibility…");
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, op = active] {
        watcher->deleteLater();
        if (active != op)
            return;
        if (!watcher->result()) {
            finish(tr("The model did not pass its local compatibility check. Your previous choice is unchanged."));
            return;
        }
        activate();
    });
    watcher->setFuture(QtConcurrent::run(
        [check = check_engine, dir = active->directory, model = active->model, stop = active->cancelled] {
            try {
                if (stop->load() || !directory_safe(dir))
                    return false;
                const processing_budget::Scope limited(std::make_shared<processing_budget::Runtime>());
                return check(model, dir) && !stop->load();
            } catch (const std::exception &) {
                return false;
            }
        }));
    emit progress();
}

void ContentModels::release(std::function<void()> continuation) {
    if (!quiesce) {
        continuation();
        return;
    }
    retiring = true;
    emit progress();
    quiesce([owner = QPointer<ContentModels>(this), done = std::move(continuation)]() mutable {
        if (!owner || !owner->retiring)
            return;
        owner->retiring = false;
        done();
        emit owner->progress();
    });
}

void ContentModels::activate() {
    const auto op = active;
    release([this, op] {
        if (op != active) {
            emit changed();
            return;
        }
        const auto &model = op->model;
        auto next = *choices;
        const auto previous = package_folder(model.id);
        QString target;
        if (op->download) {
            const auto generation = QUuid::createUuid().toString(QUuid::Id128);
            target = root + '/' + model.id + '-' + generation;
            if (!directory_safe(root) || !directory_safe(op->directory) || QFileInfo::exists(target) ||
                !QDir().rename(op->directory, target)) {
                finish(tr("Cannot write the model files."));
                emit changed();
                return;
            }
            next.folders.insert(model.id, generation);
        }
        next.selected.insert(key(model.task), model.id);
        if (model.task == model_task::speech)
            next.external.clear();
        // One atomic record switches all artifacts. Publish only after the package is complete.
        if (!publish(next)) {
            if (!target.isEmpty() && !QDir().rename(target, op->directory))
                erase(model, target);
            finish(tr("Cannot write the model files."));
        } else {
            invalid.remove(model.id);
            const bool cleaned = !op->download || previous.isEmpty() || erase(model, previous);
            finish(cleaned ? QString{} : tr("Some model files could not be removed."));
        }
        emit changed();
    });
}

void ContentModels::finish(const QString &error) {
    auto op = std::exchange(active, {});
    if (op) {
        op->cancelled->store(true);
        if (op->reply) {
            auto *reply = op->reply;
            op->reply = nullptr;
            reply->disconnect(this);
            if (reply->isRunning())
                reply->abort();
            reply->deleteLater();
        }
        if (op->output.isOpen())
            op->output.cancelWriting();
    }
    failure = error;
    emit progress();
}

void ContentModels::cancel() {
    if (active)
        finish({});
}

bool ContentModels::erase(const pack &model, const QString &path) {
    if (path.isEmpty() || !QFileInfo::exists(path))
        return true;
    if (!directory_safe(root) || !directory_safe(path))
        return false;
    bool ok = true;
    for (const auto &file : model.files) {
        QFile local(path + '/' + file.name);
        if (local.exists() && (!ordinary(QFileInfo(local)) || !local.remove()))
            ok = false;
    }
    // Never delete a directory recursively. Preserve all unrelated files.
    if (QDir(path).isEmpty())
        QDir().rmdir(path);
    return ok;
}

void ContentModels::remove_pack(const QString &id) {
    const auto *model = find(id);
    if (busy() || !model || !valid(*model))
        return;
    release([this, id, model = *model] {
        const auto path = package_folder(id);
        auto next = *choices;
        if (next.selected.value(key(model.task))
                .toString(model.task == model_task::visuals ? QString(legacy_vision) : QString{}) == id)
            next.selected.insert(key(model.task), QString{});
        next.folders.remove(id);
        if (!publish(next)) {
            finish(tr("Cannot write the model files."));
        } else {
            invalid.remove(id);
            const auto cleared = erase(model, path);
            const auto pending = erase(model, staging(root, id));
            finish(cleared && pending ? QString{} : tr("Some model files could not be removed."));
        }
        emit changed();
    });
}

void ContentModels::attach_speech(const QString &path) {
    if (busy())
        return;
    const auto info = QFileInfo(path);
    const auto relative = QDir(root).relativeFilePath(info.absoluteFilePath());
    if (!info.isAbsolute() || !ordinary(info) || (!relative.startsWith("../") && !QDir::isAbsolutePath(relative))) {
        finish(tr("Choose a local Whisper model outside the managed model folder."));
        return;
    }
    failure.clear();
    active = std::make_shared<transfer>();
    active->message = tr("Checking compatibility…");
    auto *watcher = new QFutureWatcher<bool>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, op = active, path] {
        watcher->deleteLater();
        if (active != op)
            return;
        if (!watcher->result()) {
            finish(tr("This is not a supported Whisper model."));
            return;
        }
        release([this, path, op] {
            auto next = *choices;
            next.selected.remove(key(model_task::speech));
            next.external = path;
            if (active == op)
                finish(publish(next) ? QString{} : tr("Cannot write the model files."));
            emit changed();
        });
    });
    watcher->setFuture(QtConcurrent::run([path] { return content_speech::valid_model(path); }));
    emit progress();
}

void ContentModels::detach_speech() {
    if (busy() || choices->external.isEmpty())
        return;
    release([this] {
        auto next = *choices;
        next.external.clear();
        finish(publish(next) ? QString{} : tr("Cannot write the model files."));
        emit changed();
    });
}
