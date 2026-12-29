#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <stdexcept>

#include "ContentWorker.h"
#include "FileCollection.h"
#include "FileQuery.h"
#include "PathHelpers.h"
#include "SearchQuery.h"

namespace {
const QStringList targets{"names", "everywhere", "content", "photos", "video", "documents", "ocr", "speech"};
constexpr qsizetype max_length = 1024 * 1024;
constexpr qsizetype max_exclusions = 2048;

[[noreturn]] void invalid() {
    throw std::invalid_argument("Invalid file collection");
}

bool valid_path(const QString &path) {
    // Profiles can be restored on a different platform. Never resolve a path or touch a drive while validating.
    return !path.isEmpty() && path.size() <= 32768 && !path.contains(QChar::Null) && !path.startsWith(':') &&
           (path.startsWith('/') || path.startsWith("\\\\") ||
            (path.size() > 2 && path[0].isLetter() && path[1] == ':' && (path[2] == '/' || path[2] == '\\')));
}

void validate(const file_collection &rule) {
    const auto target = static_cast<int>(rule.target);
    if (target < 0 || target >= targets.size() || rule.sort_mode < 0 || rule.sort_mode > 6 ||
        (!rule.folder.isEmpty() && !valid_path(rule.folder)) || rule.extensions.size() > 64 ||
        rule.excluded.size() > max_exclusions)
        invalid();
    for (const auto &path : rule.excluded)
        if (!valid_path(path))
            invalid();
    for (const auto &suffix : rule.extensions) {
        if (suffix.isEmpty() || suffix.size() > 32 || suffix != suffix.toLower())
            invalid();
        for (const auto c : suffix)
            if (!c.isLetterOrNumber() && c != '_' && c != '-')
                invalid();
    }
}

QJsonArray sorted(const QSet<QString> &values) {
    auto list = values.values();
    list.sort();
    return QJsonArray::fromStringList(list);
}

QSet<QString> strings(const QJsonValue &value, qsizetype limit) {
    if (!value.isArray() || value.toArray().size() > limit)
        invalid();
    QSet<QString> result;
    for (const auto &item : value.toArray()) {
        if (!item.isString())
            invalid();
        result.insert(item.toString());
    }
    return result;
}
}

bool file_collection::valid_query(const QString &query) {
    // Deleting a tag rewrites saved queries. It must never uncover a direct path or a calculator command.
    const auto terms = search_query::without_tags(query);
    if (search_query::is_path(terms))
        return false;
    const auto calculation = search_query::calculate(terms);
    return !calculation.recognized || (!calculation.value && search_query::file_pattern(terms).has_value());
}

bool file_collection::accepts_query(const QString &query) const {
    return valid_query(query) && (!expressions || search_query::parse_file_expression(query).valid());
}

bool file_collection::accepts(const QString &path) const {
    if (paused)
        return false;
    if (!folder.isEmpty() || !excluded.isEmpty()) {
        const auto key = normalized_path(path);
        if (!folder.isEmpty() && !key.startsWith(folder.endsWith('/') ? folder : folder + '/'))
            return false;
        if (excluded.contains(key))
            return false;
    }
    if (!pictures && extensions.isEmpty())
        return true;
    const auto suffix = QFileInfo(path).suffix().toLower();
    return (!pictures || ContentWorker::supports_image(suffix)) &&
           (extensions.isEmpty() || extensions.contains(suffix));
}

QString file_collection::serialize() const {
    validate(*this);
    QJsonObject data{{"target", targets.at(static_cast<int>(target))},
                     {"folder", folder},
                     {"extensions", sorted(extensions)},
                     {"excluded", sorted(excluded)},
                     {"sort", sort_mode},
                     {"paused", paused},
                     {"pictures", pictures}};
    if (expressions)
        data.insert("syntax", 2);
    const auto text = QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact));
    if (text.size() > max_length)
        invalid();
    return text;
}

file_collection file_collection::parse(const QString &text) {
    if (text.isEmpty() || text.size() > max_length)
        invalid();
    const auto object = QJsonDocument::fromJson(text.toUtf8()).object();
    const bool expressions = object.contains("syntax");
    if ((expressions && object.value("syntax").toInt() != 2) || object.size() != (expressions ? 8 : 7) ||
        !object.value("folder").isString() || !object.value("paused").isBool() || !object.value("pictures").isBool())
        invalid();
    const auto target = targets.indexOf(object.value("target").toString());
    if (target < 0)
        invalid();
    file_collection result;
    result.expressions = expressions;
    result.target = static_cast<file_search_target>(target);
    result.folder = object.value("folder").toString();
    result.extensions = strings(object.value("extensions"), 64);
    result.excluded = strings(object.value("excluded"), max_exclusions);
    result.sort_mode = object.value("sort").toInt(-1);
    result.paused = object.value("paused").toBool();
    result.pictures = object.value("pictures").toBool();
    validate(result);
    if (!result.folder.isEmpty())
        result.folder = normalized_path(result.folder);
    QSet<QString> paths;
    for (const auto &path : std::as_const(result.excluded))
        paths.insert(normalized_path(path));
    result.excluded = std::move(paths);
    return result;
}
