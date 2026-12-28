#include <algorithm>
#include <limits>
#include <QCryptographicHash>
#include <QFuture>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QtConcurrentRun>
#include <QThreadPool>
#include <QUuid>

#include "ActivityHistory.h"
#include "ArchiveStorage.h"
#include "PathHelpers.h"
#include "ProfileSettings.h"

namespace {
using mode = ActivityHistory::mode;
using interval = ActivityHistory::interval;
using counts = ActivityHistory::counts;
constexpr qsizetype max_bytes = 16 * 1024 * 1024;
constexpr qint64 checkpoint_ms = 60000;

struct summary {
    mode status = mode::off;
    QHash<QString, counts> totals;
    QSet<QString> excluded;
    QVector<interval> periods;
};

QString digest(const QByteArray &value) {
    return QString::fromLatin1(QCryptographicHash::hash(value, QCryptographicHash::Sha256).toHex());
}

bool valid_digest(const QString &key) {
    return key.size() == 64 &&
           std::ranges::all_of(key, [](QChar c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

bool read_file(const QString &path, const QString &identity, summary &out) {
    const QFileInfo info(path);
    if (info.isSymLink())
        return false;
    if (!info.exists())
        return true;
    QFile file(path);
    if (!info.isFile() || !file.open(QIODevice::ReadOnly) || file.size() > max_bytes)
        return false;
    const auto json = QJsonDocument::fromJson(file.read(max_bytes + 1)).object();
    const auto status = json.value("mode").toString();
    if (json.value("format").toInt() != 1 || json.value("owner").toString() != identity ||
        (status != "recording" && status != "paused" && status != "off") || !json.value("totals").isObject() ||
        !json.value("excluded").isArray() || !json.value("periods").isArray())
        return false;
    summary result;
    result.status = status == "recording" ? mode::recording : status == "paused" ? mode::paused : mode::off;
    for (const auto &value : json.value("excluded").toArray()) {
        const auto key = value.toString();
        if (!valid_digest(key))
            return false;
        result.excluded.insert(key);
    }
    const auto totals = json.value("totals").toObject();
    for (auto it = totals.begin(); it != totals.end(); ++it) {
        const auto row = it.value().toArray();
        if (!valid_digest(it.key()) || row.size() != 2 || row[0].toInteger() <= 0 || row[1].toInteger() <= 0 ||
            result.excluded.contains(it.key()))
            return false;
        result.totals.insert(it.key(), {row[0].toInteger(), row[1].toInteger()});
    }
    for (const auto &value : json.value("periods").toArray()) {
        const auto row = value.toArray();
        if (row.size() != 2 || row[0].toInteger() <= 0 || row[1].toInteger() < row[0].toInteger())
            return false;
        result.periods.append({row[0].toInteger(), row[1].toInteger()});
    }
    out = std::move(result);
    return true;
}

bool write_file(const QString &path, const QString &identity, const summary &data) {
    QJsonObject totals;
    QJsonArray excluded, periods;
    for (auto it = data.totals.cbegin(); it != data.totals.cend(); ++it)
        totals.insert(it.key(), QJsonArray{it->starts, it->last_start_ms});
    for (const auto &key : data.excluded)
        excluded.append(key);
    for (const auto &span : data.periods)
        periods.append(QJsonArray{span.begin_ms, span.end_ms});
    const auto status = data.status == mode::recording ? "recording" : data.status == mode::paused ? "paused" : "off";
    const auto bytes = QJsonDocument(QJsonObject{{"format", 1},
                                                 {"owner", identity},
                                                 {"mode", status},
                                                 {"totals", totals},
                                                 {"excluded", excluded},
                                                 {"periods", periods}})
                           .toJson(QJsonDocument::Compact);
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    return bytes.size() <= max_bytes && !QFileInfo(path).isSymLink() && file.open(QIODevice::WriteOnly) &&
           file.setPermissions(QFile::ReadOwner | QFile::WriteOwner) && file.write(bytes) == bytes.size() &&
           file.commit();
}

struct process {
    quint64 birth;
    quint32 parent;
    QString key;
};
using instances = QHash<quint32, process>;

bool child_of_same_app(const process &item, const instances &current, const instances &previous) {
    auto parent = item.parent;
    auto latest = item.birth;
    QSet<quint32> visited;
    while (parent && !visited.contains(parent)) {
        visited.insert(parent);
        const auto candidate = current.constFind(parent);
        // A parent can exit and its PID can be reused between two polls. A process
        // born after the child cannot be its parent. Try the earlier reading instead.
        const auto &snapshot =
            candidate != current.cend() && candidate->birth && candidate->birth <= latest ? current : previous;
        const auto ancestor = snapshot.constFind(parent);
        // A reused PID is not evidence of ancestry.
        if (ancestor == snapshot.cend() || !ancestor->birth || ancestor->birth > latest)
            break;
        if (ancestor->key == item.key)
            return true;
        latest = ancestor->birth;
        parent = ancestor->parent;
    }
    return false;
}
}

QString ActivityHistory::library_binding(const QString &path) {
    // SQLite changes the size and modification time during ordinary use. A restore
    // publishes a different file under the old path, which requires a new grant.
    const auto file = archive::storage::inspect_space(QFileInfo(path).canonicalFilePath(), false);
    if (!file.revision.valid())
        return {};
    return digest(file.revision.identity + '\0' + QByteArray::number(file.created));
}

class ActivityHistory::State {
public:
    QString settings_file;
    QString library_file;
    QString binding;
    QString marker;
    QString token;
    QString path;
    std::unique_ptr<QLockFile> reservation;
    QByteArray salt;
    QString owner;
    summary data;
    QHash<QString, QString> catalog;
    instances previous;
    QSet<QString> awaiting_baseline;
    quint64 cutoff = 0;
    quint64 revision = 0;
    qint64 last_elapsed = -1;
    qint64 checkpoint = 0;
    bool registered = false;
    bool detached = false;
    bool failed = false;
    bool changed = false;
    bool urgent = false;
    QThreadPool pool;
    QFuture<bool> saving;

    State(const QString &settings_path, const QString &library)
        : settings_file(settings_path), library_file(library), binding(library_binding(library)) {
        pool.setMaxThreadCount(1);
        QSettings settings(settings_file, QSettings::IniFormat);
        settings.setFallbacksEnabled(false);
        if (binding.isEmpty()) {
            detached = failed = true;
            return;
        }
        const auto location = digest(normalized_path(QFileInfo(settings_file).absoluteFilePath()).toUtf8() + '\0' +
                                     normalized_path(QFileInfo(library).absoluteFilePath()).toUtf8());
        const auto legacy = "observations/" + location;
        const auto previous_binding = settings.value(legacy + "/library").toString();
        // Keep old totals and exclusions available. A path-only grant is never enough
        // to resume, and a replacement library must not overwrite the old history.
        const bool existing = settings.contains(legacy) && (previous_binding.isEmpty() || previous_binding == binding);
        const auto scope = existing ? location : digest(location.toUtf8() + '\0' + binding.toUtf8());
        marker = "observations/" + scope;
        path = QFileInfo(settings_file).dir().filePath("activity-" + scope + ".json");
        reservation = std::make_unique<QLockFile>(path + ".lock");
        reservation->setStaleLockTime(0);
        token = settings.value(marker).toString();
        registered = !QUuid::fromString(token).isNull();
        if (!registered)
            token = QUuid::createUuid().toString(QUuid::WithoutBraces);
        // This random local grant is excluded from profile backups. A new
        // profile, machine or library cannot silently opt itself in.
        salt = profile_settings::profile_identity(settings).toUtf8() + scope.toUtf8() + token.toUtf8();
        owner = digest(salt);
        failed = settings.status() != QSettings::NoError ||
                 (registered && (!reservation->tryLock() || !read_file(path, owner, data)));
        // A saved recording snapshot alone must never undo a later pause or revocation.
        if (data.status == mode::recording && (settings.value(marker + "/library").toString() != binding ||
                                               settings.value(marker + "/recording").toString() != "true"))
            data.status = mode::off;
    }

    ~State() {
        finish(true);
        if (!failed && changed)
            write_file(path, owner, data);
    }

    QString key(const QString &executable) const {
        if (executable.isEmpty())
            return {};
        const auto path = normalized_path(executable);
        const auto prepared = catalog.constFind(path);
        return prepared == catalog.cend() ? digest(salt + path.toUtf8()) : *prepared;
    }

    void reset() {
        previous.clear();
        awaiting_baseline.clear();
        last_elapsed = -1;
        cutoff = 0;
    }

    bool finish(bool wait) {
        if (saving.isValid()) {
            if (!wait && !saving.isFinished())
                return false;
            if (!saving.result()) {
                failed = true;
                reset();
            }
            saving = {};
        }
        return true;
    }

    enum class edit { consent, exclusion, clear };

    bool commit(summary next, edit action) {
        // Drain the writer before changing consent, exclusions or clearing data.
        // An older queued checkpoint must never restore a deleted observation.
        finish(true);
        if (action != edit::exclusion)
            reset();
        // Revoking consent must still work when the library disappeared. A new
        // grant can only target the same library that supplied this catalog.
        if (!reservation || (next.status == mode::recording && library_binding(library_file) != binding)) {
            detached = failed = true;
            return false;
        }
        if (failed && action != edit::clear && next.status == mode::recording) {
            // A checkpoint can fail while the exclusion prompt is open or
            // while draining the writer. Only the current owner can revoke
            // the grant, even if the summary is still unwritable.
            if (action != edit::exclusion || detached || !registered || !reservation->isLocked())
                return false;
            next.status = mode::off;
        }
        // An older writer must not resurrect cleared counts or re-enable recording on exit.
        // A never-enabled library acquires no lock until the first explicit settings change.
        if (!reservation->isLocked() && !reservation->tryLock()) {
            failed = true;
            return false;
        }
        QSettings settings(settings_file, QSettings::IniFormat);
        settings.setFallbacksEnabled(false);
        settings.sync();
        const auto existing = settings.value(marker).toString();
        if (settings.status() != QSettings::NoError || (registered ? existing != token : !existing.isEmpty())) {
            failed = true;
            return false;
        }
        // Suspend the local grant before replacing the summary. If a pause, clear
        // or exclusion fails, an older snapshot cannot silently resume recording.
        settings.setValue(marker, token);
        settings.setValue(marker + "/library", binding);
        settings.setValue(marker + "/recording", false);
        settings.sync();
        if (settings.status() != QSettings::NoError) {
            failed = true;
            return false;
        }
        registered = true;
        failed = !write_file(path, owner, next);
        if (failed)
            return false;
        if (next.status == mode::recording) {
            settings.setValue(marker + "/recording", true);
            settings.sync();
            if (settings.status() != QSettings::NoError) {
                settings.setValue(marker + "/recording", false);
                failed = true;
                return false;
            }
        }
        data = std::move(next);
        ++revision;
        changed = urgent = false;
        return true;
    }

    void save(qint64 elapsed_ms) {
        if (!changed || (!urgent && elapsed_ms - checkpoint < checkpoint_ms) || !finish(false) || failed)
            return;
        changed = urgent = false;
        checkpoint = elapsed_ms;
        // The serialized form contains no paths, titles, process names, command
        // lines, PIDs or system samples. Only copy aggregates to the writer.
        saving = QtConcurrent::run(&pool,
                                   [path = path, owner = owner, data = data] { return write_file(path, owner, data); });
    }
};

ActivityHistory::ActivityHistory(const QString &settings_file, const QString &library_file)
    : state(std::make_unique<State>(settings_file, library_file)) {
}
ActivityHistory::~ActivityHistory() = default;

ActivityHistory::mode ActivityHistory::status() const {
    return state->failed ? mode::off : state->data.status;
}
bool ActivityHistory::failed() const {
    return state->failed;
}
bool ActivityHistory::in_use() const {
    return state->reservation && !state->reservation->isLocked() &&
           state->reservation->error() == QLockFile::LockFailedError;
}
bool ActivityHistory::library_available() const {
    return !state->detached;
}
quint64 ActivityHistory::revision() const {
    return state->revision;
}
bool ActivityHistory::excluded(const QString &path) const {
    return state->data.excluded.contains(state->key(path));
}
ActivityHistory::counts ActivityHistory::observed(const QString &path) const {
    return state->data.totals.value(state->key(path));
}
const QVector<ActivityHistory::interval> &ActivityHistory::periods() const {
    return state->data.periods;
}

bool ActivityHistory::set_mode(mode value) {
    // A write error makes status() report off before the saved permission
    // has been revoked. An explicit off request must still reach commit().
    if (state->data.status == value)
        return !failed();
    auto next = state->data;
    next.status = value;
    return state->commit(std::move(next), State::edit::consent);
}

bool ActivityHistory::set_excluded(const QString &executable, bool exclude) {
    const auto key = state->key(executable);
    if (key.isEmpty() || !state->catalog.contains(normalized_path(executable)))
        return false;
    if (state->data.excluded.contains(key) == exclude)
        return !failed();
    auto next = state->data;
    if (exclude) {
        next.totals.remove(key);
        next.excluded.insert(key);
    } else
        next.excluded.remove(key);
    if (!state->commit(std::move(next), State::edit::exclusion))
        return false;
    // Including an app starts its own baseline. Other applications can continue
    // across this change without losing a start or gaining an artificial gap.
    if (!exclude)
        state->awaiting_baseline.insert(key);
    return true;
}

bool ActivityHistory::clear() {
    if (!library_available())
        return false;
    auto next = state->data;
    next.status = status();
    next.periods.clear();
    next.totals.clear();
    return state->commit(std::move(next), State::edit::clear);
}

ActivityHistory::Catalog ActivityHistory::prepare_catalog() const {
    Catalog result;
    result.salt = state->salt;
    return result;
}

QString ActivityHistory::Catalog::add(const QString &executable) {
    if (executable.isEmpty())
        return {};
    const auto canonical =
        QDir::fromNativeSeparators(executable).startsWith("//") ? QString{} : QFileInfo(executable).canonicalFilePath();
    const auto raw = normalized_path(executable);
    const auto path = canonical.isEmpty() ? raw : normalized_path(canonical);
    auto key = keys.value(path);
    if (key.isEmpty())
        key = digest(salt + path.toUtf8());
    keys.insert(path, key);
    keys.insert(raw, key);
    if (raw != path)
        aliases.insert(digest(salt + raw.toUtf8()), key);
    return path;
}

void ActivityHistory::apply_catalog(Catalog catalog) {
    if (catalog.salt != state->salt)
        return;
    // Older versions saved exclusions under the spelling of a shortcut.
    for (auto it = catalog.aliases.cbegin(); it != catalog.aliases.cend(); ++it) {
        if (state->data.excluded.remove(it.key())) {
            state->data.excluded.insert(it.value());
            state->data.totals.remove(it.value());
        }
    }
    state->catalog = std::move(catalog.keys);
}

QStringList ActivityHistory::set_catalog(const QStringList &executables) {
    auto catalog = prepare_catalog();
    QStringList paths;
    paths.reserve(executables.size());
    for (const auto &executable : executables)
        paths.append(catalog.add(executable));
    apply_catalog(std::move(catalog));
    return paths;
}

void ActivityHistory::suspend() {
    state->reset();
    state->urgent = true;
    state->save(state->checkpoint);
}

void ActivityHistory::append(const Heartbeat::system_sample &sample, qint64 timestamp_ms, qint64 elapsed_ms) {
    if (status() == mode::recording)
        append(sample, timestamp_ms, elapsed_ms, library_binding(state->library_file));
}

void ActivityHistory::append(const Heartbeat::system_sample &sample, qint64 timestamp_ms, qint64 elapsed_ms,
                             const QString &binding) {
    auto &s = *state;
    s.finish(false);
    if (status() != mode::recording)
        return;
    if (binding != s.binding) {
        // A live swap must not carry the old consent into a different catalog.
        // Flush the old totals under their original identity before stopping.
        set_mode(mode::off);
        s.detached = s.failed = true;
        return;
    }
    if (!sample.available || timestamp_ms <= 0 || elapsed_ms < 0) {
        suspend();
        return;
    }
    auto &spans = s.data.periods;
    const bool continuous = s.last_elapsed >= 0 && !spans.isEmpty() &&
                            UsageHistory::continuous(timestamp_ms - spans.back().end_ms, elapsed_ms - s.last_elapsed);
    instances current;
    current.reserve(sample.processes.size());
    for (const auto &entry : sample.processes) {
        if (!entry.sample.pid)
            continue;
        auto key = entry.executable.isEmpty() ? QString{} : s.catalog.value(normalized_path(entry.executable));
        // A still-running parent's image may become inaccessible. Preserve only a
        // previously verified identity, never an association based on PID alone.
        if (continuous && entry.executable.isEmpty() && entry.sample.start_time) {
            const auto prior = s.previous.constFind(entry.sample.pid);
            if (prior != s.previous.cend() && prior->birth == entry.sample.start_time)
                key = prior->key;
        }
        current.insert(entry.sample.pid, {entry.sample.start_time, entry.parent_pid, key});
    }
    if (!continuous) {
        // The first sample after startup, a pause, a clock jump, sleep or a lost
        // reading establishes a baseline. No execution can be inferred across it.
        spans.append({timestamp_ms, timestamp_ms});
        s.urgent = true;
    } else {
        spans.back().end_ms = timestamp_ms;
        for (auto it = current.cbegin(); it != current.cend(); ++it) {
            if (it->key.isEmpty() || it->birth <= s.cutoff || s.data.excluded.contains(it->key) ||
                s.awaiting_baseline.contains(it->key))
                continue;
            const auto prior = s.previous.constFind(it.key());
            if ((prior != s.previous.cend() && (!prior->birth || prior->birth == it->birth)) ||
                child_of_same_app(*it, current, s.previous))
                continue;
            auto &total = s.data.totals[it->key];
            if (total.starts < std::numeric_limits<qint64>::max())
                ++total.starts;
            total.last_start_ms = timestamp_ms;
            ++s.revision;
            s.urgent = true;
        }
    }
    s.awaiting_baseline.clear();
    s.previous = std::move(current);
    s.last_elapsed = elapsed_ms;
    s.cutoff = sample.birth_cutoff;
    s.changed = true;
    s.save(elapsed_ms);
}
