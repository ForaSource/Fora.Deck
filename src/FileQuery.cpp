#include <algorithm>
#include <functional>
#include <limits>
#include <QCoreApplication>

#include "ContentVideo.h"
#include "ContentWorker.h"
#include "FileManager.h"
#include "FileQuery.h"
#include "PathHelpers.h"

namespace search_query {
const QSet<QString> &document_extensions() {
    // Filename filters work independently of the installed text decoders.
    static const QSet<QString> types = {"pdf",  "doc",  "docx", "odt",   "rtf",     "txt", "md",  "markdown", "tex",
                                        "epub", "mobi", "xls",  "xlsx",  "xlsb",    "ods", "csv", "tsv",      "ppt",
                                        "pptx", "odp",  "odg",  "pages", "numbers", "key", "srt", "vtt"};
    return types;
}

std::optional<file_field> file_type_word(const QString &word, type_context context) {
    // Keep the established visual hints and the broader, dated vocabulary for existing rules.
    static const QSet<QString> photos = {"фото",   "фотография", "фотографии", "картинка", "картинки",
                                         "снимок", "photo",      "photos",     "picture",  "image"};
    static const QSet<QString> videos = {"видео", "видеоролик", "ролик", "video", "clip"};
    const auto token = word.toCaseFolded();
    if (photos.contains(token))
        return file_field::picture;
    if (videos.contains(token))
        return file_field::video;
    if (context == type_context::visual)
        return {};
    static const QSet<QString> images = {"скриншот",   "скриншоты",   "снимки", "изображения", "изображение",
                                         "screenshot", "screenshots", "images", "pictures"};
    static const QSet<QString> documents = {"документ", "документы", "document", "documents"};
    if (images.contains(token))
        return file_field::picture;
    if (documents.contains(token))
        return file_field::document;
    if (token == "videos")
        return file_field::video;
    if (context == type_context::dated)
        return {};
    static const QSet<QString> movies = {"видеоролики", "ролики", "видеофайлы", "видеозаписи", "clips", "movies"};
    static const QSet<QString> sounds = {"аудио",  "аудиозаписи", "аудиофайлы", "музыка",
                                         "музыку", "audio",       "music",      "songs"};
    static const QSet<QString> archives = {"архив", "архивы", "archive", "archives"};
    if (movies.contains(token))
        return file_field::video;
    if (sounds.contains(token))
        return file_field::audio;
    if (archives.contains(token))
        return file_field::archive;
    return {};
}

namespace {
QString tr(const char *text) {
    return QCoreApplication::translate("FileQuery", text);
}

std::optional<bool> check_condition(const file_condition &condition, const file_match &match,
                                    std::optional<bool> confirmed) {
    using enum file_field;
    switch (condition.field) {
    case tag:
        if (condition.value.isEmpty())
            return {};
        return has_tag(match.tags, condition.value);
    case extension:
        return !match.directory && condition.extensions.contains(match.extension);
    case size:
        if (match.directory || match.size < 0)
            return {};
        return match.size >= condition.minimum && match.size <= condition.maximum;
    case path: {
        const auto key = normalized_path(match.path);
        const auto &root = condition.value;
        return key.startsWith(root) &&
               (key.size() == root.size() ? match.directory : root.endsWith('/') || key.at(root.size()) == '/');
    }
    case video:
        return !match.directory && content_video::supported(match.extension);
    case picture:
        return !match.directory && (ContentWorker::supports_image(match.extension) || match.extension == "svg");
    case audio: {
        static const QSet<QString> types{"mp3", "wav", "flac", "ogg",  "opus", "m4a",
                                         "aac", "wma", "aif",  "aiff", "alac", "mka"};
        return !match.directory && types.contains(match.extension);
    }
    case document:
        return !match.directory && document_extensions().contains(match.extension);
    case archive: {
        static const QSet<QString> types{"zip", "7z",  "rar", "tar", "gz",   "tgz", "bz2",
                                         "xz",  "zst", "cab", "lz",  "lzma", "tbz", "txz"};
        return !match.directory && types.contains(match.extension);
    }
    case empty:
        if (!match.available)
            return {};
        if (match.directory)
            return match.empty_directory;
        if (match.size < 0)
            return {};
        return match.size == 0;
    case duplicate:
        return match.available && !match.directory ? confirmed : std::nullopt;
    case period:
    case created: {
        const auto &date = condition.period;
        if ((date.field == file_period::source::modified && !match.modified) ||
            (date.field == file_period::source::created && !match.created) ||
            (date.field == file_period::source::added && !match.added) ||
            (date.field == file_period::source::opened &&
             (match.last_used <= 0 || match.last_used > std::numeric_limits<qint64>::max() / 1000)))
            return {};
        return date.contains(match.modified, match.added, match.last_used, match.created);
    }
    case exclusion:
        if (condition.pattern)
            return condition.pattern->match(match.name.normalized(QString::NormalizationForm_C)).hasMatch();
        if (!condition.value.isEmpty())
            return match.name.contains(condition.value, Qt::CaseInsensitive);
        if (!condition.exclusion)
            return {};
        return condition.exclusion->rank(SearchQuery::prepare(match.name, {}, match.tags), false) >= 0;
    }
    return {};
}

bool is_file_type(file_field field) {
    using enum file_field;
    return field == video || field == picture || field == audio || field == document || field == archive;
}

// A query never evaluates more than 16 branches, even with alternating AND/OR groups.
constexpr int max_branches = 16;
constexpr int max_tokens = 128;
constexpr int max_depth = 16;
constexpr qsizetype max_length = 32768;

std::optional<qint64> bytes(const QString &input) {
    static const QRegularExpression format(R"(^([0-9]+)(?:[.,]([0-9]{1,6}))?([a-z]*)$)");
    static const QHash<QString, qint64> units{{"", 1},
                                              {"b", 1},
                                              {"kb", 1000},
                                              {"mb", 1000000},
                                              {"gb", 1000000000},
                                              {"tb", 1000000000000LL},
                                              {"kib", 1LL << 10},
                                              {"mib", 1LL << 20},
                                              {"gib", 1LL << 30},
                                              {"tib", 1LL << 40}};
    const auto parts = format.match(input);
    if (!parts.hasMatch())
        return {};
    const auto factor = units.value(parts.captured(3));
    bool ok = false;
    const auto whole = parts.captured(1).toLongLong(&ok);
    if (!ok || !factor || whole > std::numeric_limits<qint64>::max() / factor)
        return {};
    const auto fraction = parts.captured(2);
    qint64 divisor = 1;
    for (qsizetype i = 0; i < fraction.size(); ++i)
        divisor *= 10;
    // At most six fractional digits and a 1 TiB multiplier keep this product below 2^63.
    const auto scaled = fraction.toLongLong() * factor;
    if (scaled % divisor || whole * factor > std::numeric_limits<qint64>::max() - scaled / divisor)
        return {};
    return whole * factor + scaled / divisor;
}

bool size_range(file_condition &filter, const QString &value) {
    const auto split = value.indexOf("..");
    if (split >= 0) {
        const auto lower = bytes(value.left(split));
        const auto upper = bytes(value.mid(split + 2));
        if (!lower || !upper || *lower > *upper)
            return false;
        filter.minimum = *lower;
        filter.maximum = *upper;
        return true;
    }
    static const QRegularExpression comparison(R"(^(<=|>=|<|>|=)?(.+)$)");
    const auto parts = comparison.match(value);
    const auto op = parts.captured(1);
    const auto number = bytes(parts.captured(2));
    if (!number || (op == ">" && *number == std::numeric_limits<qint64>::max()))
        return false;
    if (op.startsWith('>')) {
        filter.minimum = *number + (op == ">");
        filter.maximum = std::numeric_limits<qint64>::max();
    } else if (op.startsWith('<')) {
        filter.maximum = *number - (op == "<");
    } else {
        filter.minimum = filter.maximum = *number;
    }
    return true;
}

file_period calendar_date(const QString &value, const QDateTime &now) {
    if (value == "today" || value == "yesterday" || value == "сегодня" || value == "вчера")
        return parse_file_period(value, now);
    const auto day = QDate::fromString(value, Qt::ISODate);
    if (!day.isValid() || day.toString(Qt::ISODate) != value)
        return {};
    file_period period;
    period.set_calendar_range(day, day.addDays(1), now);
    return period;
}

enum class token_type { word, filter, open, close, all, any, negate };
struct token {
    token_type type;
    query_span span;
    file_condition condition{};
};

struct node {
    token item;
    int left = -1;
    int right = -1;
    query_span span;
};

bool tag_at(const QString &source, qsizetype offset) {
    return source.at(offset) == '#' ||
           (source.at(offset) == '-' && offset + 1 < source.size() && source.at(offset + 1) == '#');
}

qsizetype word_end(const QString &source, qsizetype start, bool grouped, bool &quoted) {
    const bool tag = tag_at(source, start);
    const bool path = QStringView(source).sliced(start).startsWith(u"path:", Qt::CaseInsensitive);
    auto end = start;
    for (; end < source.size(); ++end) {
        const auto ch = source.at(end);
        if (!quoted && (ch.isSpace() || (grouped && ch == ')')))
            break;
        if (!tag && !path && ch == '\\' && end + 1 < source.size() && source.at(end + 1) == '"') {
            ++end;
            continue;
        }
        if (!tag && ch == '"')
            quoted = !quoted;
    }
    return end;
}

QString unquote(QString value) {
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
        return value.mid(1, value.size() - 2);
    return value;
}

QString explicit_filter(token &item, const QString &raw, const QDateTime &now) {
    auto &filter = item.condition;
    filter.span = item.span;
    if (tag_at(raw, 0)) {
        filter.field = file_field::tag;
        filter.negated = raw.startsWith('-');
        filter.value = raw.mid(filter.negated ? 2 : 1);
    } else {
        const auto colon = raw.indexOf(':');
        if (colon < 0)
            return {};
        const auto name = raw.left(colon).toCaseFolded();
        const auto original = raw.mid(colon + 1);
        const auto value = original.toCaseFolded();
        if (name == "ext") {
            filter.field = file_field::extension;
            for (auto extension : value.split(';')) {
                if (extension.startsWith('.'))
                    extension.remove(0, 1);
                if (extension.isEmpty() || extension.size() > 32 || filter.extensions.size() >= 64 ||
                    !std::ranges::all_of(extension,
                                         [](QChar c) { return c.isLetterOrNumber() || c == '_' || c == '-'; }))
                    return tr("Enter extensions separated by a semicolon, for example ext:pdf;docx.");
                filter.extensions.insert(extension);
            }
        } else if (name == "size") {
            filter.field = file_field::size;
            if (!size_range(filter, value))
                return tr("Use a size such as size:>5GB or size:100MB..1GiB. 1 GB = 1,000 MB. 1 GiB = 1,024 MiB.");
        } else if (name == "path") {
            filter.field = file_field::path;
            const auto directory = unquote(original);
            if (directory.isEmpty() || directory.contains('"') || directory.contains(QChar::Null))
                return tr("Enter a folder path. Use quotes around spaces.");
            auto path = QDir::fromNativeSeparators(directory);
            // Accept a Windows query on Linux without resolving its path on the current system.
            if (path.size() > 2 && path[0].isLetter() && path[1] == ':' && (path[2] == '/' || path[2] == '\\'))
                path.replace('\\', '/');
            else if (!path.startsWith('/'))
                return tr("Use the full path to a connected folder.");
            filter.value = normalized_path(path);
        } else if (name == "dm" || name == "dc") {
            filter.field = name == "dm" ? file_field::period : file_field::created;
            filter.period = calendar_date(value, now);
            if (filter.field == file_field::created)
                filter.period.field = file_period::source::created;
            if (!filter.period.active())
                return tr("Use today, yesterday or a date in YYYY-MM-DD format.");
        } else {
            static const QHash<QString, file_field> types{
                {"video", file_field::video},        {"picture", file_field::picture}, {"audio", file_field::audio},
                {"document", file_field::document},  {"archive", file_field::archive}, {"empty", file_field::empty},
                {"duplicate", file_field::duplicate}};
            if (!value.isEmpty() || !types.contains(name))
                return {};
            filter.field = types.value(name);
        }
    }
    item.type = token_type::filter;
    return {};
}
}

bool file_condition::accepts(const file_match &match, std::optional<bool> confirmed) const {
    const auto result = check_condition(*this, match, confirmed);
    return result && *result != negated;
}

bool file_clause::accepts(const file_match &match, std::optional<bool> duplicate) const {
    return std::ranges::all_of(conditions, [&](const auto &condition) { return condition.accepts(match, duplicate); });
}

bool file_clause::uses(file_field field) const {
    return std::ranges::any_of(conditions, [&](const auto &condition) { return condition.field == field; });
}

bool file_clause::has_type() const {
    return std::ranges::any_of(conditions, [](const auto &condition) { return is_file_type(condition.field); });
}

struct expression_tree {
    QString text;
    QVector<node> nodes;
    int root = -1;

    // Drop a leaf and only the operators that lose an operand. Preserve the spelling of untouched subtrees.
    QString rewrite(int index, const std::function<QString(const token &)> &transform) const {
        if (index < 0)
            return text;
        const auto &part = nodes.at(index);
        if (part.left < 0)
            return part.item.type == token_type::filter ? transform(part.item) : part.span.text(text);
        const auto &first = nodes.at(part.left);
        auto left = rewrite(part.left, transform);
        if (part.right < 0)
            return left.isEmpty() ? QString{}
                                  : text.mid(part.span.start, first.span.start - part.span.start) + left +
                                        text.mid(first.span.end(), part.span.end() - first.span.end());
        auto right = rewrite(part.right, transform);
        if (left.isEmpty() || right.isEmpty())
            return left + right;
        return left + text.mid(first.span.end(), nodes.at(part.right).span.start - first.span.end()) + right;
    }
};

namespace {
class ExpressionParser {
    using clauses = QVector<file_clause>;
    file_expression result;
    std::shared_ptr<expression_tree> tree = std::make_shared<expression_tree>();
    QVector<token> tokens;
    qsizetype position = 0;
    const QDateTime &now;

    void error(qsizetype offset, const QString &message) {
        if (result.valid()) {
            result.error_position = offset;
            result.error = message;
        }
    }

    void too_complex(qsizetype offset) {
        error(offset, tr("This query is too complex. Use fewer conditions or groups."));
    }

    void tokenize() {
        const auto &text = tree->text;
        int depth = 0;
        for (qsizetype offset = 0; offset < text.size();) {
            const auto ch = text.at(offset);
            if (ch.isSpace()) {
                ++offset;
                continue;
            }
            if (tokens.size() >= max_tokens) {
                too_complex(offset);
                return;
            }
            if (ch == '(' || ch == ')') {
                depth += ch == '(' ? 1 : -1;
                tokens.append(token{ch == '(' ? token_type::open : token_type::close, {offset++, 1}});
                continue;
            }
            bool quoted = false;
            const auto end = word_end(text, offset, depth > 0, quoted);
            if (quoted) {
                error(offset, tr("Close the double quote."));
                return;
            }
            token item{token_type::word, {offset, end - offset}};
            const auto raw = item.span.text(text);
            if (raw.compare("AND", Qt::CaseInsensitive) == 0)
                item.type = token_type::all;
            else if (raw.compare("OR", Qt::CaseInsensitive) == 0)
                item.type = token_type::any;
            else if (raw.compare("NOT", Qt::CaseInsensitive) == 0)
                item.type = token_type::negate;
            else if (const auto message = explicit_filter(item, raw, now); !message.isEmpty()) {
                error(offset, message);
                return;
            }
            tokens.append(std::move(item));
            offset = end;
        }
    }

    // A word is eligible for inference only outside typed filters, tags, paths and quoted text.
    QString word(qsizetype index) const {
        if (index < 0 || index >= tokens.size() || tokens.at(index).type != token_type::word)
            return {};
        auto text = tokens.at(index).span.text(tree->text);
        if (text.contains('"') || text.contains('/') || text.contains('\\') || text.contains(':') || is_path(text))
            return {};
        if (text.endsWith(','))
            text.chop(1);
        return text.toCaseFolded();
    }

    void inferred(qsizetype first, qsizetype end, file_condition filter) {
        const auto start = tokens.at(first).span.start;
        filter.span = {start, tokens.at(end - 1).span.end() - start};
        filter.inferred = true;
        tokens[first] = token{token_type::filter, filter.span, std::move(filter)};
        if (end > first + 1)
            tokens.remove(first + 1, end - first - 1);
    }

    static QString unit_name(QString word) {
        if (word.endsWith("байтов"))
            word.chop(2);
        else if (word.endsWith("байта") || word.endsWith("bytes"))
            word.chop(1);
        static const auto units = [] {
            QHash<QString, QString> names;
            const auto add = [&](const QString &unit, const QString &spellings) {
                names.insert(unit.toLower(), unit);
                for (const auto &name : spellings.split(' '))
                    names.insert(name, unit);
            };
            add("B", "б байт byte");
            add("KB", "кб килобайт kilobyte");
            add("MB", "мб мегабайт megabyte");
            add("GB", "гб гигабайт gigabyte");
            add("TB", "тб терабайт terabyte");
            add("KiB", "киб кибибайт kibibyte");
            add("MiB", "миб мебибайт mebibyte");
            add("GiB", "гиб гибибайт gibibyte");
            add("TiB", "тиб тебибайт tebibyte");
            return names;
        }();
        return units.value(word);
    }

    void sizes() {
        static const QHash<QString, QString> operators{
            {"больше", ">"},    {"более", ">"},        {"крупнее", ">"},     {"свыше", ">"},     {"тяжелее", ">"},
            {"меньше", "<"},    {"менее", "<"},        {"легче", "<"},       {"не более", "<="}, {"не больше", "<="},
            {"не менее", ">="}, {"не меньше", ">="},   {"минимум", ">="},    {"максимум", "<="}, {"ровно", "="},
            {"размером", "="},  {"larger than", ">"},  {"bigger than", ">"}, {"more than", ">"}, {"greater than", ">"},
            {"over", ">"},      {"smaller than", "<"}, {"less than", "<"},   {"under", "<"},     {"at least", ">="},
            {"at most", "<="},  {"up to", "<="},       {"exactly", "="}};
        static const QRegularExpression digits(R"(^([0-9]+(?:[.,][0-9]{1,6})?)(\p{L}*)$)");
        const auto mask_in_phrase = [&](qsizetype i) {
            auto begin = i;
            while (begin > 0 && tokens.at(begin - 1).type == token_type::word)
                --begin;
            while (begin < tokens.size() && tokens.at(begin).type == token_type::word) {
                const auto part = word(begin++);
                if (part.contains('*') || part.contains('?'))
                    return true;
            }
            return false;
        };
        for (qsizetype i = 0; i < tokens.size(); ++i) {
            const auto first = word(i);
            if (first.isEmpty())
                continue;
            const auto pair = first + ' ' + word(i + 1);
            const auto two = operators.contains(pair);
            const auto op = operators.value(two ? pair : first);
            if (op.isEmpty() || mask_in_phrase(i))
                continue;
            auto next = i + (two ? 2 : 1);
            const auto amount = word(next++);
            const auto literal = digits.match(amount);
            auto number = literal.captured(1);
            if (!literal.hasMatch()) {
                const auto quantity = file_quantity(amount);
                if (!quantity)
                    continue;
                number = QString::number(*quantity);
            }
            const auto suffix = literal.captured(2);
            const auto unit = unit_name(suffix.isEmpty() ? word(next++) : suffix);
            if (unit.isEmpty())
                continue;
            file_condition filter;
            filter.field = file_field::size;
            filter.value = op + number + unit;
            if (!size_range(filter, filter.value.toLower()))
                continue;
            auto start = i;
            if (word(start - 1) == "размером")
                --start;
            if (word(start - 1) == "не") {
                --start;
                filter.negated = true;
            }
            inferred(start, after_connector(next), std::move(filter));
            i = start;
        }
    }

    qsizetype after_connector(qsizetype end) const {
        if (end + 1 >= tokens.size() || tokens.at(end + 1).type != token_type::word)
            return end;
        const auto connector = word(end);
        return connector == "где" || connector == "where" ? end + 1 : end;
    }

    void dates() {
        // Keep natural dates in their own branch. Map simplified date spans to original tokens
        // so a graphical edit never changes a quoted phrase or a neighboring filter.
        for (qsizetype i = 0; i < tokens.size();) {
            if (tokens.at(i).type != token_type::word) {
                ++i;
                continue;
            }
            const auto begin = i;
            auto end = begin;
            QStringList words;
            while (end < tokens.size() && tokens.at(end).type == token_type::word) {
                const auto value = word(end++);
                words.append(value.isEmpty() ? QStringLiteral("_") : value);
            }
            const auto period = parse_file_period(words.join(' '), now);
            if (!period.active()) {
                i = end;
                continue;
            }
            qsizetype offset = 0;
            while (i < end && offset < period.start)
                offset += words.at(i++ - begin).size() + 1;
            auto start = i;
            while (i < end && offset < period.start + period.length)
                offset += words.at(i++ - begin).size() + 1;
            if (start == i)
                continue;
            file_condition condition;
            condition.field = period.field == file_period::source::created ? file_field::created : file_field::period;
            condition.period = period;
            if (word(start - 1) == "не") {
                --start;
                condition.negated = true;
            }
            inferred(start, after_connector(i), std::move(condition));
            i = start + 1;
        }
    }

    void types() {
        static const QSet<QString> requests{"найди",    "найти", "найдите", "покажи", "показать",
                                            "покажите", "отыщи", "find",    "show",   "list"};
        for (qsizetype i = 0; i < tokens.size(); ++i) {
            const auto field = file_type_word(word(i), type_context::request);
            if (!field)
                continue;
            auto start = i;
            const bool negative = word(start - 1) == "не" || word(start - 1) == "кроме";
            if (negative)
                --start;
            if (word(start - 1) == "мои" || word(start - 1) == "my")
                --start;
            if (word(start - 1) == "все" || word(start - 1) == "all")
                --start;
            if ((word(start - 1) == "мне" || word(start - 1) == "me") && requests.contains(word(start - 2)))
                --start;
            if (requests.contains(word(start - 1)))
                --start;
            auto next = after_connector(i + 1);
            if (word(i + 1) == "of" && i + 2 < tokens.size() && tokens.at(i + 2).type == token_type::word)
                next = i + 2;
            const bool requested = start < i - (negative ? 1 : 0) || next > i + 1;
            bool constraint = false, mask = false, before = false, after = false;
            const auto inspect = [&](qsizetype index, bool &has_words) {
                const auto &item = tokens.at(index);
                if (item.type == token_type::filter) {
                    const auto kind = item.condition.field;
                    constraint |= kind == file_field::size || kind == file_field::period || kind == file_field::created;
                } else if (item.type == token_type::word) {
                    has_words = true;
                    const auto value = word(index);
                    mask |= value.contains('*') || value.contains('?');
                } else
                    return false;
                return true;
            };
            for (auto k = start; k > 0 && inspect(k - 1, before); --k) {
            }
            for (auto k = next; k < tokens.size() && inspect(k, after); ++k) {
            }
            // Single words, ordinary names and multi-word filename masks remain literal.
            if (mask || (before && after) || (!constraint && !requested && !negative))
                continue;
            file_condition filter;
            filter.field = *field;
            filter.negated = negative;
            inferred(start, next, std::move(filter));
            i = start;
        }
    }

    bool at(token_type type) const { return position < tokens.size() && tokens.at(position).type == type; }

    int add(token item, int left = -1, int right = -1) {
        const auto first = right >= 0 ? tree->nodes.at(left).span.start : item.span.start;
        const auto end = right >= 0  ? tree->nodes.at(right).span.end()
                         : left >= 0 ? qMax(item.span.end(), tree->nodes.at(left).span.end())
                                     : item.span.end();
        tree->nodes.append(node{std::move(item), left, right, {first, end - first}});
        return static_cast<int>(tree->nodes.size() - 1);
    }

    int primary(int depth) {
        if (position == tokens.size() || at(token_type::close) || at(token_type::all) || at(token_type::any)) {
            error(position == tokens.size() ? tree->text.size() : tokens.at(position).span.start,
                  tr("Enter a condition or phrase here."));
            return -1;
        }
        auto item = tokens.at(position++);
        if (depth > max_depth) {
            too_complex(item.span.start);
            return -1;
        }
        if (item.type == token_type::negate) {
            const auto child = primary(depth + 1);
            return child < 0 ? -1 : add(std::move(item), child);
        }
        if (item.type == token_type::open) {
            if (at(token_type::close)) {
                error(item.span.start, tr("Add a condition inside the parentheses."));
                return -1;
            }
            const auto child = disjunction(depth + 1);
            if (child < 0)
                return -1;
            if (!at(token_type::close)) {
                error(item.span.start, tr("Close the parenthesis."));
                return -1;
            }
            item.span.length = tokens.at(position++).span.end() - item.span.start;
            return add(std::move(item), child);
        }
        return add(std::move(item));
    }

    int conjunction(int depth) {
        auto left = primary(depth);
        while (left >= 0 && position < tokens.size() && !at(token_type::any) && !at(token_type::close)) {
            const auto op = at(token_type::all) ? tokens.at(position++)
                                                : token{token_type::all, {tokens.at(position).span.start, 0}};
            const auto right = primary(depth);
            if (right < 0)
                return -1;
            left = add(op, left, right);
        }
        return left;
    }

    int disjunction(int depth) {
        auto left = conjunction(depth);
        while (left >= 0 && at(token_type::any)) {
            const auto op = tokens.at(position++);
            const auto right = conjunction(depth);
            if (right < 0)
                return -1;
            left = add(op, left, right);
        }
        return left;
    }

    clauses compile(int index, bool inverted = false) {
        const auto &part = tree->nodes.at(index);
        if (part.left < 0) {
            file_clause clause;
            const auto &item = part.item;
            if (item.type == token_type::filter) {
                auto condition = item.condition;
                condition.negated ^= inverted;
                result.filters.append(condition);
                clause.conditions.append(std::move(condition));
            } else if (inverted) {
                file_condition negative;
                negative.field = file_field::exclusion;
                negative.negated = true;
                negative.span = item.span;
                auto value = item.span.text(tree->text);
                negative.pattern = file_pattern(value);
                if (value.startsWith('"') && value.endsWith('"'))
                    negative.value = unquote(value).replace("\\\"", "\"");
                else if (!negative.pattern)
                    negative.exclusion.emplace(value);
                clause.conditions.append(std::move(negative));
            } else
                clause.text = item.span.text(tree->text);
            return {clause};
        }
        if (part.right < 0)
            return compile(part.left, inverted != (part.item.type == token_type::negate));
        auto left = compile(part.left, inverted);
        if (left.isEmpty())
            return {};
        const auto right = compile(part.right, inverted);
        if (right.isEmpty())
            return {};
        // Distribute AND over OR, applying De Morgan before expansion. Bound both work and memory.
        if ((part.item.type == token_type::any) != inverted) {
            if (left.size() + right.size() <= max_branches)
                return left + right;
        } else if (left.size() * right.size() <= max_branches) {
            clauses combined;
            combined.reserve(left.size() * right.size());
            for (const auto &a : std::as_const(left)) {
                for (const auto &b : right) {
                    auto clause = a;
                    if (!b.text.isEmpty()) {
                        if (!clause.text.isEmpty())
                            clause.text += ' ';
                        clause.text += b.text;
                    }
                    clause.conditions += b.conditions;
                    combined.append(std::move(clause));
                }
            }
            return combined;
        }
        too_complex(part.item.span.start);
        return {};
    }

public:
    ExpressionParser(const QString &source, const QDateTime &time) : now(time) { tree->text = source; }

    file_expression parse() {
        if (tree->text.size() > max_length) {
            too_complex(max_length);
            return result;
        }
        tokenize();
        if (!result.valid())
            return result;
        result.tree = tree;
        if (tokens.isEmpty()) {
            result.branches.append(file_clause{});
            return result;
        }
        sizes();
        dates();
        types();
        tree->root = disjunction(0);
        if (!result.valid())
            return result;
        if (position < tokens.size()) {
            error(tokens.at(position).span.start, tr("Remove the extra closing parenthesis."));
            return result;
        }
        result.branches = compile(tree->root);
        return result;
    }
};
}

file_expression parse_file_expression(const QString &text, const QDateTime &now, bool expressions) {
    if (expressions && !is_path(text))
        return ExpressionParser(text, now).parse();
    const auto period = parse_file_period(text, now, expressions);
    file_expression result;
    file_clause clause;
    clause.text = period.terms;
    clause.original_syntax = !expressions;
    if (period.active()) {
        file_condition filter;
        filter.field = file_field::period;
        filter.period = period;
        clause.conditions.append(std::move(filter));
    }
    result.branches.append(std::move(clause));
    return result;
}

bool file_expression::complex() const {
    return branches.size() != 1 || branches.front().uses(file_field::exclusion);
}

bool file_expression::conflicting() const {
    // Report contradictions only when every OR branch has a known empty intersection.
    return !branches.isEmpty() && std::ranges::all_of(branches, [](const auto &branch) {
        std::optional<file_field> type;
        std::optional<QSet<QString>> extensions;
        QVector<QPair<qint64, qint64>> excluded_sizes;
        QHash<int, QPair<qint64, qint64>> periods;
        QHash<QString, bool> tags;
        bool require_duplicate = false;
        QString path;
        const auto folder_prefix = [](const QString &folder) { return folder.endsWith('/') ? folder : folder + '/'; };
        const auto date_field = [](const file_condition &condition) {
            return condition.field == file_field::created ? -1 : static_cast<int>(condition.period.field);
        };
        qint64 lower = 0, upper = std::numeric_limits<qint64>::max();
        for (const auto &condition : branch.conditions) {
            if (condition.field == file_field::tag) {
                const auto key = tag_name_key(condition.value);
                if (tags.contains(key) && tags.value(key) != condition.negated)
                    return true;
                tags.insert(key, condition.negated);
            }
            if (condition.negated)
                continue;
            if (is_file_type(condition.field)) {
                if (type && *type != condition.field)
                    return true;
                type = condition.field;
                continue;
            }
            switch (condition.field) {
            case file_field::duplicate:
                require_duplicate = true;
                break;
            case file_field::extension:
                if (extensions)
                    extensions->intersect(condition.extensions);
                else
                    extensions = condition.extensions;
                if (extensions->isEmpty())
                    return true;
                break;
            case file_field::size:
                lower = qMax(lower, condition.minimum);
                upper = qMin(upper, condition.maximum);
                break;
            case file_field::empty:
                upper = 0;
                break;
            case file_field::period:
            case file_field::created: {
                const auto &period = condition.period;
                const auto field = date_field(condition);
                auto span = periods.value(field, {period.from_ms, period.until_ms});
                span.first = qMax(span.first, period.from_ms);
                span.second = qMin(span.second, period.until_ms);
                if (span.first >= span.second)
                    return true;
                periods.insert(field, span);
                break;
            }
            case file_field::path: {
                const auto folder = folder_prefix(condition.value);
                if (folder.startsWith(path))
                    path = folder;
                else if (!path.startsWith(folder))
                    return true;
                break;
            }
            default:
                break;
            }
        }
        // An exclusion is a conflict only when it covers every remaining candidate in this branch.
        for (const auto &condition : branch.conditions) {
            if (!condition.negated)
                continue;
            if (type == condition.field)
                return true;
            switch (condition.field) {
            case file_field::extension:
                if (extensions)
                    extensions->subtract(condition.extensions);
                break;
            case file_field::size:
                excluded_sizes.append({condition.minimum, condition.maximum});
                break;
            case file_field::period:
            case file_field::created: {
                const auto span = periods.constFind(date_field(condition));
                if (span != periods.cend() && condition.period.from_ms <= span->first &&
                    condition.period.until_ms >= span->second)
                    return true;
                break;
            }
            case file_field::path:
                if (path.startsWith(folder_prefix(condition.value)))
                    return true;
                break;
            case file_field::empty:
                excluded_sizes.append({0, 0});
                break;
            case file_field::duplicate:
                if (require_duplicate)
                    return true;
                break;
            default:
                break;
            }
        }
        if (lower > upper)
            return true;
        // Walk from the first possible byte count. Only advance when the next count fits in qint64.
        std::ranges::sort(excluded_sizes);
        for (const auto &[first, last] : std::as_const(excluded_sizes)) {
            if (first > lower)
                break;
            if (last >= upper)
                return true;
            lower = qMax(lower, last + 1);
        }
        if (extensions) {
            return std::ranges::none_of(*extensions, [&](const auto &ext) {
                file_match sample;
                sample.extension = ext;
                return std::ranges::all_of(branch.conditions, [&](const auto &condition) {
                    return !is_file_type(condition.field) || condition.accepts(sample);
                });
            });
        }
        return false;
    });
}

bool file_expression::describes(file_field type) const {
    return std::ranges::any_of(branches, [type](const auto &branch) {
        return !branch.text.trimmed().isEmpty() && !file_pattern(branch.text) &&
               std::ranges::any_of(branch.conditions, [type](const auto &condition) {
                   return condition.field == type && !condition.negated;
               });
    });
}

bool file_expression::uses(file_field field) const {
    return std::ranges::any_of(branches, [&](const auto &branch) { return branch.uses(field); });
}

QString file_expression::without_filter(qsizetype position) const {
    if (!tree || !valid())
        return {};
    const auto rewrite = [&](bool spell_types) {
        return tree->rewrite(tree->root, [&](const token &item) {
            if (position < 0 || position == item.span.start)
                return QString{};
            const auto &condition = item.condition;
            if (spell_types && condition.inferred && is_file_type(condition.field)) {
                using enum file_field;
                const auto keyword = condition.field == video      ? "video:"
                                     : condition.field == picture  ? "picture:"
                                     : condition.field == document ? "document:"
                                     : condition.field == audio    ? "audio:"
                                                                   : "archive:";
                return (condition.negated ? QStringLiteral("NOT ") : QString{}) + QLatin1String(keyword);
            }
            return item.span.text(tree->text);
        });
    };
    const auto result = rewrite(false);
    if (position < 0)
        return result;
    // Without its size or time qualifier, "videos" is also a perfectly valid filename.
    // Keep an existing type constraint when the shortened query would lose that context.
    const auto parsed = parse_file_expression(result);
    for (const auto &filter : filters) {
        if (filter.inferred && filter.span.start != position && is_file_type(filter.field)) {
            const auto same = [&](const auto &other) {
                return other.negated == filter.negated && other.field == filter.field;
            };
            const auto expected = std::ranges::count_if(
                filters, [&](const auto &other) { return other.span.start != position && same(other); });
            if (std::ranges::count_if(parsed.filters, same) != expected)
                return rewrite(true);
        }
    }
    return result;
}

QString rewrite_file_tag(const QString &text, const QString &old_name, const QString &new_name) {
    if (!text.contains('#'))
        return text;
    const auto expression = parse_file_expression(text);
    if (!expression.tree || !expression.valid())
        return rewrite_tag(text, old_name, new_name);
    const auto key = tag_name_key(old_name);
    bool changed = false;
    const auto updated = expression.tree->rewrite(expression.tree->root, [&](const token &item) {
        if (item.condition.field != file_field::tag || tag_name_key(item.condition.value) != key)
            return item.span.text(text);
        changed = true;
        return new_name.isEmpty() ? QString{} : (item.condition.negated ? "-#" : "#") + new_name;
    });
    return changed ? updated : text;
}

QString file_expression::without_filters() const {
    return without_filter(-1);
}

QString file_expression::with_filter(const QString &filter) const {
    if (!tree || !valid())
        return {};
    const auto text = tree->text.trimmed();
    if (text.isEmpty())
        return filter;
    if (filter.isEmpty())
        return text;
    const auto parsed = parse_file_expression(filter);
    if (parsed.valid() && parsed.filters.size() == 1 && std::ranges::all_of(branches, [&](const auto &branch) {
            return std::ranges::any_of(branch.conditions, [&](const auto &condition) {
                const auto &candidate = parsed.filters.first();
                if (condition.negated != candidate.negated || condition.field != candidate.field)
                    return false;
                switch (condition.field) {
                case file_field::path:
                    return condition.value == candidate.value;
                case file_field::size:
                    return condition.minimum == candidate.minimum && condition.maximum == candidate.maximum;
                case file_field::extension:
                    return condition.extensions == candidate.extensions;
                case file_field::period:
                case file_field::created:
                    return condition.period.field == candidate.period.field &&
                           condition.period.from_ms == candidate.period.from_ms &&
                           condition.period.until_ms == candidate.period.until_ms;
                case file_field::tag:
                    return tag_name_key(condition.value) == tag_name_key(candidate.value);
                default:
                    return true;
                }
            });
        }))
        return text;
    if (tree->root >= 0 && tree->nodes.at(tree->root).item.type == token_type::any)
        return '(' + text + ") AND " + filter;
    return text + ' ' + filter;
}

QString file_expression::diagnostic() const {
    return valid() ? QString{} : tr("At character %1 · %2").arg(error_position + 1).arg(error);
}

filter_hint suggest_file_filter(const QString &text, qsizetype cursor) {
    if (cursor < 0 || cursor > text.size() || text.size() > max_length || is_path(text))
        return {};
    qsizetype offset = 0;
    while (offset < text.size()) {
        if (text.at(offset).isSpace() || text.at(offset) == '(' || text.at(offset) == ')') {
            ++offset;
            continue;
        }
        bool quoted = false;
        const auto end = word_end(text, offset, true, quoted);
        if (cursor <= end) {
            if (cursor < offset + 2 || quoted || tag_at(text, offset))
                return {};
            const auto word = text.mid(offset, end - offset);
            struct hint {
                const char *example;
                const char *description;
            };
            static constexpr hint hints[] = {{"ext:pdf;docx", "Extensions, separated by a semicolon"},
                                             {"size:>5GB", "File size · 1 GB = 1000 MB, 1 GiB = 1024 MiB"},
                                             {"size:100MB..1GiB", "Size range, including both ends"},
                                             {"dm:today", "Modified today"},
                                             {"dm:yesterday", "Modified yesterday"},
                                             {"dc:yesterday", "Created yesterday, when known"},
                                             {"dc:today", "Created today, when known"},
                                             {"path:\"\"", "Folder and subfolders · enter the full path"},
                                             {"video:", "Videos"},
                                             {"audio:", "Audio files"},
                                             {"picture:", "Pictures"},
                                             {"document:", "Documents"},
                                             {"archive:", "Archives"},
                                             {"empty:", "Empty files and verified empty folders"},
                                             {"duplicate:", "Verified copies from the last duplicate check"}};
            for (const auto &hint : hints) {
                const auto example = QString::fromLatin1(hint.example);
                if (example.size() > word.size() && example.startsWith(word, Qt::CaseInsensitive))
                    return {{offset, end - offset}, example, tr(hint.description)};
            }
            return {};
        }
        offset = end;
    }
    return {};
}
}
