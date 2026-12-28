#include <QCryptographicHash>
#include <QSettings>
#include <QtEndian>
#include <QTimeZone>

#include "ArchiveStorage.h"
#include "PathHelpers.h"

namespace archive {
namespace {
// Keep the local INI bounded. A record is a path fingerprint, two content digests and the date of the last verified copy.
constexpr qsizetype fingerprint_size = 32;
constexpr qsizetype record_size = fingerprint_size * 3 + sizeof(qint64);
constexpr qsizetype record_limit = 10000;

QByteArray fingerprint(const QString &path) {
    return QCryptographicHash::hash(normalized_path(path).toUtf8(), QCryptographicHash::Sha256);
}

QString key_for(const QString &path) {
    return "archive/checks/" + QString::fromLatin1(fingerprint(path).toHex());
}

bool important(const QSettings &settings, const QString &path) {
    const auto key = normalized_path(path);
    const auto folders = important_folders(settings);
    return std::any_of(folders.cbegin(), folders.cend(),
                       [&](const QString &folder) { return normalized_path(folder) == key; });
}

struct record {
    QByteArray digest;
    QByteArray verified;
    qint64 verified_ms;
    qsizetype offset = 0;
};

QHash<QByteArray, record> unpack(const QByteArray &data) {
    QHash<QByteArray, record> entries;
    if (data.size() > record_limit * record_size || data.size() % record_size)
        return entries;
    for (qsizetype offset = 0; offset < data.size(); offset += record_size) {
        const auto key = data.mid(offset, fingerprint_size);
        entries.insert(key, {data.mid(offset + fingerprint_size, fingerprint_size),
                             data.mid(offset + 2 * fingerprint_size, fingerprint_size),
                             qFromLittleEndian<qint64>(data.constData() + offset + 3 * fingerprint_size), offset});
    }
    return entries;
}
}

void storage::forget_check(QSettings &settings, const QString &source) {
    settings.remove(key_for(source));
}

qint64 storage::first_reference_check(const QSettings &settings, const QStringList &folders) {
    // Checks belong to a single reference. Changing the reference clears them.
    qint64 first = 0;
    for (const auto &path : folders) {
        const auto checked = settings.value(key_for(path)).toMap().value("checked").toDateTime();
        if (checked.isValid() && (!first || checked.toMSecsSinceEpoch() < first))
            first = checked.toMSecsSinceEpoch();
    }
    return first;
}

namespace {
check_summary read_check(const QSettings &settings, const QString &source, const folder &target, bool with_records) {
    check_summary summary;
    summary.target = target;
    const auto values = settings.value(key_for(source)).toMap();
    if (values.isEmpty()) {
        if (!with_records)
            summary.source.path = source;
        return summary;
    }
    summary.checked = values.value("checked").toDateTime();
    summary.source = {source, values.value("volume").toString(), values.value("identity").toByteArray(),
                      values.value("createdNs").toLongLong()};
    if (!values.contains("createdNs") && summary.checked.isValid())
        summary.source.legacy_check_ms = summary.checked.toMSecsSinceEpoch();
    summary.verified = values.value("verified").toInt();
    summary.single = values.value("single").toInt();
    summary.changed = values.value("changed").toInt();
    summary.unchecked = values.value("unchecked").toInt();
    summary.partial = values.value("partial").toBool();
    summary.limited = values.value("limited").toBool();
    summary.drives = static_cast<placement>(values.value("drives").toInt());
    if (with_records)
        summary.records = values.value("records").toByteArray();
    return summary;
}
}

check_summary last_check(const QSettings &settings, const QString &source) {
    if (!important(settings, source))
        return {};
    return read_check(settings, source, reference_location(settings), true);
}

QVector<check_summary> last_checks(const QSettings &settings) {
    const auto folders = important_folders(settings);
    const auto target = storage::read_reference(settings, &folders);
    QVector<check_summary> checks;
    checks.reserve(folders.size());
    for (const auto &path : folders)
        checks.append(read_check(settings, path, target, false));
    return checks;
}

void remember_check(QSettings &settings, const report &result) {
    const auto &summary = result.history;
    if (!result.ready() || result.operation != task::compare || settings.property("profile_locked").toBool() ||
        !summary.checked.isValid() || summary.checked != result.checked ||
        !storage::same_location(reference_location(settings), result.target) ||
        !important(settings, result.source.path))
        return;
    if (result.target.created_ns && !settings.contains("archive/createdNs")) {
        settings.setValue("archive/createdNs", result.target.created_ns);
        settings.remove("archive/checkedBefore");
    }
    settings.setValue(key_for(result.source.path), QVariantMap{{"volume", result.source.volume},
                                                               {"identity", result.source.identity},
                                                               {"createdNs", result.source.created_ns},
                                                               {"checked", summary.checked},
                                                               {"verified", summary.verified},
                                                               {"single", summary.single},
                                                               {"changed", summary.changed},
                                                               {"unchecked", summary.unchecked},
                                                               {"partial", summary.partial},
                                                               {"limited", summary.limited},
                                                               {"drives", int(summary.drives)},
                                                               {"records", summary.records}});
}

void storage::update_history(report &result) {
    if (!result.ready() || result.operation != task::compare || result.history.target != result.target)
        return;
    auto &summary = result.history;
    const bool comparable = same_location(summary.source, result.source) && summary.checked.isValid();
    const auto known = comparable ? unpack(summary.records) : QHash<QByteArray, record>{};
    result.previous_check = comparable ? summary.checked : QDateTime{};
    const auto incomplete = summary.partial || summary.limited;
    // Missing rows from a partial walk are not evidence of deletion. Preserve their slots
    // even when newly discovered files would otherwise fill the entire history budget.
    const bool merge = result.partial && !known.isEmpty();
    auto previous_records = merge ? summary.records : QByteArray{};
    summary = {};
    summary.records = std::move(previous_records);
    summary.source = result.source;
    summary.target = result.target;
    summary.checked = result.checked;
    summary.partial = result.partial;
    summary.drives = result.drives;
    const auto save = [&](const QByteArray &key, const record &value) {
        const auto old = known.constFind(key);
        const bool replace = merge && old != known.cend();
        if (!replace && summary.records.size() >= record_limit * record_size) {
            summary.limited = true;
            return;
        }
        QByteArray encoded;
        encoded.reserve(record_size);
        encoded.append(key);
        encoded.append(value.digest);
        encoded.append(value.verified);
        const auto little = qToLittleEndian(value.verified_ms);
        encoded.append(reinterpret_cast<const char *>(&little), sizeof(little));
        if (replace)
            summary.records.replace(old->offset, record_size, encoded);
        else
            summary.records.append(encoded);
    };
    QHash<QByteArray, QByteArray> identities;
    for (const auto &item : std::as_const(result.entries)) {
        if (item.digest.isEmpty())
            continue;
        auto found = identities.find(item.digest);
        if (found == identities.end())
            identities.insert(item.digest, item.original.identity);
        else if (*found != item.original.identity)
            found->clear();
    }
    for (auto &item : result.entries) {
        item.single = false;
        item.changed_since = {};
        item.new_since_check = false;
        item.edited_since_check = false;
        const auto key = fingerprint(item.relative);
        const auto previous = known.constFind(key);
        if (item.digest.size() != fingerprint_size || item.state == status::unchecked || item.state == status::failed) {
            ++summary.unchecked;
            // A transient read error neither verifies a file nor erases the date of the last verified copy.
            if (previous != known.cend())
                save(key, *previous);
            continue;
        }
        item.new_since_check = comparable && !incomplete && previous == known.cend();
        item.edited_since_check = previous != known.cend() && previous->digest != item.digest;
        QByteArray verified(fingerprint_size, 0);
        qint64 date = 0;
        if (item.state == status::exact || item.state == status::copied) {
            ++summary.verified;
            verified = item.digest;
            date = result.checked.toMSecsSinceEpoch();
        } else {
            if (!result.partial && identities.value(item.digest) == item.original.identity) {
                item.single = true;
                ++summary.single;
            }
            if (previous != known.cend() && previous->verified_ms > 0) {
                date = previous->verified_ms;
                verified = previous->verified;
                if (verified != item.digest) {
                    item.changed_since = QDateTime::fromMSecsSinceEpoch(date, QTimeZone::utc());
                    ++summary.changed;
                }
            }
        }
        save(key, {item.digest, verified, date});
    }
}
}
