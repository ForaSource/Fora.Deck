#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <QCoreApplication>
#include <QDir>
#include <QHash>
#include <QLocale>
#include <QRegularExpression>
#include <QTimeZone>

#include "SearchQuery.h"

QString search_query::switch_layout(const QString &text) {
    const QString latin = QStringLiteral("`qwertyuiop[]asdfghjkl;'zxcvbnm,.");
    const QString cyrillic = QStringLiteral("ёйцукенгшщзхъфывапролджэячсмитьбю");
    auto result = text.toCaseFolded();
    for (auto &character : result) {
        const auto latin_index = latin.indexOf(character);
        const auto cyrillic_index = cyrillic.indexOf(character);
        if (latin_index >= 0)
            character = cyrillic[latin_index];
        else if (cyrillic_index >= 0)
            character = latin[cyrillic_index];
    }
    return result;
}

namespace {
QString visible_syntax(QString text) {
    // Preserve offsets so dates and tags can be removed from the original without touching quoted text.
    if (!text.contains('"'))
        return text;
    bool quoted = false;
    bool tag = false;
    bool path_filter = false;
    for (qsizetype i = 0; i < text.size(); ++i) {
        auto &character = text[i];
        // A quote in an existing tag name is part of that tag, even after a rename.
        if (!quoted && (!i || text.at(i - 1).isSpace())) {
            tag = character == '#' || (character == '-' && i + 1 < text.size() && text.at(i + 1) == '#');
            path_filter = QStringView(text).sliced(i).startsWith(u"path:", Qt::CaseInsensitive);
        }
        if (tag)
            continue;
        if (!path_filter && character == '\\' && i + 1 < text.size() && text.at(i + 1) == '"') {
            if (quoted)
                character = '_';
            text[++i] = '_';
            continue;
        }
        if (character == '"')
            quoted = !quoted;
        if (quoted || character == '"')
            character = '_';
    }
    return text;
}
}

std::optional<QRegularExpression> search_query::file_pattern(const QString &text) {
    const auto visible = visible_syntax(text);
    if (!visible.contains('*') && !visible.contains('?'))
        return std::nullopt;
    // Escape every other regex metacharacter so filenames such as "report[1].txt" stay literal.
    auto expression = QRegularExpression::escape(text.normalized(QString::NormalizationForm_C));
    expression.replace(QStringLiteral("\\*"), QStringLiteral(".*"));
    expression.replace(QStringLiteral("\\?"), QStringLiteral("."));
    return QRegularExpression(QRegularExpression::anchoredPattern(expression),
                              QRegularExpression::CaseInsensitiveOption |
                                  QRegularExpression::DotMatchesEverythingOption);
}

namespace {
int named_month(const QString &name) {
    // Use fixed languages so Russian and English queries work in either UI.
    static const auto names = [] {
        QHash<QString, int> values;
        const QStringList prepositional{"январе", "феврале", "марте",    "апреле",  "мае",    "июне",
                                        "июле",   "августе", "сентябре", "октябре", "ноябре", "декабре"};
        for (int month = 1; month <= 12; ++month) {
            values.insert(prepositional[month - 1], month);
            for (const auto language : {QLocale::English, QLocale::Russian}) {
                const QLocale locale(language);
                values.insert(locale.standaloneMonthName(month).toCaseFolded(), month);
                values.insert(locale.monthName(month).toCaseFolded(), month);
            }
        }
        return values;
    }();
    return names.value(name);
}
}

bool search_query::file_period::set_calendar_range(QDate start, QDate end, const QDateTime &now) {
    // Calendar boundaries use the local zone, including 23/25-hour days.
    // A dateline change can skip a whole date. Its boundary is the next valid midnight.
    const auto boundary = [&](QDate date) {
        const auto time = date.startOfDay(now.timeRepresentation());
        return time.isValid() ? time : date.addDays(1).startOfDay(now.timeRepresentation());
    };
    const auto from = boundary(start);
    const auto until = boundary(end);
    if (!from.isValid() || !until.isValid())
        return false;
    from_ms = from.toMSecsSinceEpoch();
    until_ms = until.toMSecsSinceEpoch();
    return true;
}

std::optional<qint64> search_query::file_quantity(const QString &word) {
    static const auto values = [] {
        QHash<QString, qint64> map;
        const auto add = [&](qint64 value, const QString &names) {
            for (const auto &name : names.split(' '))
                map.insert(name, value);
        };
        add(0, "zero ноль нуля");
        add(1, "a an one один одна одну одного одной");
        add(2, "two два две двух");
        add(3, "three три трех");
        add(4, "four четыре четырех");
        add(5, "five пять пяти");
        add(6, "six шесть шести");
        add(7, "seven семь семи");
        add(8, "eight восемь восьми");
        add(9, "nine девять девяти");
        add(10, "ten десять десяти");
        add(11, "eleven одиннадцать одиннадцати");
        add(12, "twelve двенадцать двенадцати");
        add(13, "thirteen тринадцать тринадцати");
        add(14, "fourteen четырнадцать четырнадцати");
        add(15, "fifteen пятнадцать пятнадцати");
        add(16, "sixteen шестнадцать шестнадцати");
        add(17, "seventeen семнадцать семнадцати");
        add(18, "eighteen восемнадцать восемнадцати");
        add(19, "nineteen девятнадцать девятнадцати");
        add(20, "twenty двадцать двадцати");
        add(30, "thirty тридцать тридцати");
        add(40, "forty сорок сорока");
        add(50, "fifty пятьдесят пятидесяти");
        add(60, "sixty шестьдесят шестидесяти");
        add(70, "seventy семьдесят семидесяти");
        add(80, "eighty восемьдесят восьмидесяти");
        add(90, "ninety девяносто девяноста");
        add(100, "hundred сто ста");
        add(200, "двести двухсот");
        add(500, "пятьсот пятисот");
        add(1000, "тысяча тысячи thousand");
        return map;
    }();
    const auto key = word.toCaseFolded().replace(QChar(0x451), QChar(0x435));
    if (const auto value = values.constFind(key); value != values.cend())
        return value.value();
    if (key.isEmpty() || !std::ranges::all_of(key, [](QChar c) { return c.isDigit(); }))
        return {};
    bool valid = false;
    const auto number = key.toLongLong(&valid);
    return valid ? std::optional<qint64>{number} : std::nullopt;
}

bool search_query::file_period::contains(qint64 modified_ms, qint64 added_ms, qint64 opened_s,
                                         qint64 created_ms) const {
    if (!active())
        return true;
    qint64 value = modified_ms;
    if (field == source::added)
        value = added_ms;
    else if (field == source::created)
        value = created_ms;
    else if (field == source::opened) {
        if (opened_s <= 0 || opened_s > std::numeric_limits<qint64>::max() / 1000)
            return false;
        value = opened_s * 1000;
    }
    return value != 0 && value >= from_ms && value < until_ms;
}

search_query::file_period search_query::parse_file_period(const QString &text, const QDateTime &now, bool natural) {
    file_period result{text.simplified()};
    if (result.terms.isEmpty() || !now.isValid() || is_path(result.terms))
        return result;
    const auto visible = visible_syntax(result.terms);
    // Require whole words. A date inside a literal, a tag or yesterday.txt
    // remains searchable as text. Do not treat a report year as a file date.
    static const QRegularExpression date(
        QStringLiteral(
            R"((?<!\S)(?:(?:(?:за|for) )?(?<day>вчера|сегодня|позавчера|today|yesterday|the day before yesterday))"
            R"(|(?<rolling>за (?:последн(?:ий|юю)|прошедш(?:ий|ую)) (?:месяц|год|неделю)|(?:(?:in|for|over) )?(?:the )?past (?:month|year|week)))"
            R"(|(?:старше|older than) (?:(?<age>[0-9]{1,4}|\p{L}+) )?(?<ageunit>год(?:а)?|лет|месяц(?:а|ев)?|недел(?:и|ь)|дн(?:я|ей)|years?|months?|weeks?|days?))"
            R"(|(?<week>на прошлой неделе|за прошлую неделю|на этой неделе|за эту неделю|(?:(?:in|for) )?(?:the )?(?:last|previous|this) week))"
            R"(|(?<previous>в прошлом месяце|за прошлый месяц|(?:(?:in|for) )?(?:the )?(?:last|previous) month))"
            R"(|(?:за(?: последние| последний| последнюю)?|последние|(?:(?:in|for) )?(?:the )?(?:last|past)) )"
            R"((?<amount>[0-9]{1,6}|\p{L}+) (?<unit>минут(?:у|ы)?|мин|час(?:а|ов)?|день|дня|дней|сутки|суток|minutes?|mins?|hours?|days?))"
            R"(|(?:за|в|in|for) (?<month>\p{L}+)(?: (?<year>[0-9]{4})(?: года?)?)?)(?!\S))"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    auto matches = date.globalMatch(visible);
    const auto today = now.date();
    while (matches.hasNext()) {
        const auto match = matches.next();
        QDate start, end;
        if (match.hasCaptured("day")) {
            const auto day = match.captured("day").toCaseFolded();
            const auto days = day == "today" || day == "сегодня" ? 0 : day == "yesterday" || day == "вчера" ? 1 : 2;
            start = today.addDays(-days);
            end = start.addDays(1);
        } else if (match.hasCaptured("rolling")) {
            if (!natural)
                continue;
            const auto unit = match.captured("rolling").section(' ', -1).toCaseFolded();
            const auto from = unit == "месяц" || unit == "month" ? now.addMonths(-1)
                              : unit == "год" || unit == "year"  ? now.addYears(-1)
                                                                 : now.addDays(-7);
            if (!from.isValid() || now.toMSecsSinceEpoch() == std::numeric_limits<qint64>::max())
                continue;
            result.from_ms = from.toMSecsSinceEpoch();
            result.until_ms = now.toMSecsSinceEpoch() + 1;
        } else if (match.hasCaptured("ageunit")) {
            if (!natural)
                continue;
            const auto amount = match.hasCaptured("age") ? file_quantity(match.captured("age")).value_or(0) : 1;
            if (amount < 1 || amount > 9999)
                continue;
            const auto count = static_cast<int>(amount);
            const auto unit = match.captured("ageunit").toCaseFolded();
            start = unit.startsWith("год") || unit == "лет" || unit.startsWith("year") ? today.addYears(-count)
                    : unit.startsWith("месяц") || unit.startsWith("month")             ? today.addMonths(-count)
                    : unit.startsWith("недел") || unit.startsWith("week")              ? today.addDays(-7 * count)
                                                                                       : today.addDays(-count);
            if (!start.isValid())
                continue;
            end = start;
        } else if (match.hasCaptured("week")) {
            const auto week = match.captured("week").toCaseFolded();
            const bool previous = week.contains("last") || week.contains("previous") || week.contains("прошл");
            start = today.addDays(1 - today.dayOfWeek() - (previous ? 7 : 0));
            end = start.addDays(7);
        } else if (match.hasCaptured("previous")) {
            end = QDate(today.year(), today.month(), 1);
            start = end.addMonths(-1);
        } else if (match.hasCaptured("amount")) {
            const auto number = match.captured("amount");
            const auto amount = natural ? file_quantity(number).value_or(0) : number.toLongLong();
            const auto unit = match.captured("unit").toCaseFolded();
            if (amount <= 0)
                continue;
            const auto seconds = unit.startsWith("мин") || unit.startsWith("min")    ? 60
                                 : unit.startsWith("час") || unit.startsWith("hour") ? 3600
                                                                                     : 86400;
            result.from_ms = now.addSecs(-amount * seconds).toMSecsSinceEpoch();
            result.until_ms = now.addMSecs(1).toMSecsSinceEpoch();
        } else {
            const auto month = named_month(match.captured("month").toCaseFolded());
            if (!month)
                continue;
            const auto year = match.hasCaptured("year") ? match.captured("year").toInt()
                                                        : today.year() - (month > today.month() ? 1 : 0);
            start = QDate(year, month, 1);
            if (!start.isValid())
                continue;
            end = start.addMonths(1);
        }
        if (start.isValid() && !result.set_calendar_range(start, end, now))
            continue;
        if (match.hasCaptured("ageunit"))
            result.from_ms = std::numeric_limits<qint64>::min();
        auto first = match.capturedStart();
        auto last = match.capturedEnd();
        if (natural && first >= 5 && visible.mid(first - 5, 5).compare("from ", Qt::CaseInsensitive) == 0 &&
            (first == 5 || visible.at(first - 6).isSpace()))
            first -= 5;
        const auto field = [&](const QString &word) {
            static const QRegularExpression modified(
                R"(^(?:измен[её]н(?:о|а|ы|н(?:ые|ый|ое|ая))?|modified|updated|edited)$)");
            static const QRegularExpression added(
                R"(^(?:добавлен(?:о|а|ы|н(?:ые|ый|ое|ая))?|проиндексирован(?:о|а|ы|н(?:ые|ый|ое|ая))?|появились|добавил|added|indexed)$)");
            static const QRegularExpression opened(
                R"(^(?:открыт(?:о|а|ы|ые|ый|ое|ая)?|открывал(?:а|и)?|открыл(?:а|и)?|opened)$)");
            static const QRegularExpression created(
                R"(^(?:созда(?:л(?:а|и)?|вал(?:а|и)?|н(?:о|а|ы|н(?:ые|ый|ое|ая))?)|created)$)");
            static const QRegularExpression changes(R"(^(?:измен(?:ял|ил)|редактировал|обнов(?:лял|ил))(?:а|и)?$)");
            if (added.match(word).hasMatch())
                result.field = file_period::source::added;
            else if (opened.match(word).hasMatch())
                result.field = file_period::source::opened;
            else if (natural && created.match(word).hasMatch())
                result.field = file_period::source::created;
            else if (!modified.match(word).hasMatch() && !(natural && changes.match(word).hasMatch()))
                return false;
            return true;
        };
        const auto before = visible.left(first).trimmed().section(' ', -1);
        const auto after = visible.mid(last).trimmed().section(' ', 0, 0);
        if (!before.isEmpty() && field(before.toCaseFolded())) {
            first -= before.size() + 1;
            if (natural) {
                static const QRegularExpression relative(
                    R"((?<!\S)(?:(?:которые|которую|который|которое|that|which) )?(?:я|i) $)",
                    QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
                const auto owner = relative.match(visible.left(first));
                if (owner.hasMatch())
                    first = owner.capturedStart();
            }
        } else if (!after.isEmpty() && field(after.toCaseFolded()))
            last += after.size() + 1;
        result.label = match.captured();
        result.start = first;
        result.length = last - first;
        result.terms.remove(first, last - first);
        result.terms = result.terms.simplified();
        break;
    }
    return result;
}

namespace {
QString normalized_search(const QString &text) {
    return text.normalized(QString::NormalizationForm_C).toCaseFolded().simplified();
}

constexpr qsizetype maximum_fuzzy_length = 64;
constexpr qsizetype maximum_fuzzy_words = 32;
// Keep category, position and tie breakers in disjoint ranges for the shared integer rank.
constexpr int rank_stride = 1 << 20;
constexpr int abbreviation_rank = 3 * rank_stride;
constexpr int fuzzy_rank = 4 * rank_stride;

int position_rank(const qsizetype position) {
    return static_cast<int>(qMin(position, qsizetype(rank_stride / 4 - 1))) * 4;
}

int substring_rank(const QString &query, const QString &alternate, const SearchQuery::SearchField &field) {
    auto best = -1;
    const auto consider = [&field, &best](const QString &text, const int layout_penalty) {
        for (auto position = field.text.indexOf(text); position >= 0;
             position = field.text.indexOf(text, position + 1)) {
            const auto end = position + text.size();
            const auto starts_word = position == 0 || !field.text[position - 1].isLetterOrNumber();
            const auto ends_word = end == field.text.size() || !field.text[end].isLetterOrNumber();
            const auto category = starts_word ? (ends_word ? 0 : 1) : 2;
            const auto rank =
                category * rank_stride + position_rank(position) + (field.text == text ? 0 : 2) + layout_penalty;
            if (best < 0 || rank < best)
                best = rank;
            if (category == 0)
                break;
        }
    };
    consider(query, 0);
    if (alternate != query)
        consider(alternate, 1);
    return best;
}

SearchQuery::SearchField prepare_field(const QString &text) {
    SearchQuery::SearchField field;
    field.text = normalized_search(text);
    qsizetype start = 0;
    while (start < field.text.size()) {
        while (start < field.text.size() && !field.text[start].isLetterOrNumber())
            ++start;
        auto end = start;
        while (end < field.text.size() && field.text[end].isLetterOrNumber())
            ++end;
        if (end > start) {
            field.words.append(field.text.mid(start, end - start));
            field.initials.append(field.text[start]);
        }
        start = end;
    }
    return field;
}

bool abbreviation_match(const QString &query, const SearchQuery::SearchField &field) {
    if (field.words.size() < 2 || query.size() < 2 || query.size() > maximum_fuzzy_length)
        return false;
    if (field.initials.startsWith(query))
        return true;
    // Every participating word contributes a prefix, so "vscode" can mean "Visual Studio Code".
    std::array<bool, maximum_fuzzy_length + 1> previous{};
    previous[0] = true;
    const auto word_count = qMin(field.words.size(), maximum_fuzzy_words);
    for (qsizetype word_index = 0; word_index < word_count; ++word_index) {
        const auto &word = field.words[word_index];
        std::array<bool, maximum_fuzzy_length + 1> current{};
        for (qsizetype position = 0; position < query.size(); ++position) {
            if (!previous[position])
                continue;
            const auto length = qMin(word.size(), query.size() - position);
            for (qsizetype offset = 0; offset < length && word[offset] == query[position + offset]; ++offset)
                current[position + offset + 1] = true;
        }
        if (word_index > 0 && current[query.size()])
            return true;
        previous = current;
    }
    return false;
}

int typo_distance(const QString &query, const QString &candidate, const int limit) {
    const auto length = query.size();
    const auto candidate_length = candidate.size();
    if (limit == 0 || candidate_length > maximum_fuzzy_length || qAbs(length - candidate_length) > limit)
        return limit + 1;
    // A narrow band and fixed-size rows bound work even for unusually long catalog names.
    std::array<int, maximum_fuzzy_length + 1> previous_previous{};
    std::array<int, maximum_fuzzy_length + 1> previous;
    previous.fill(limit + 1);
    for (qsizetype column = 0; column <= qMin(candidate_length, qsizetype(limit)); ++column)
        previous[column] = static_cast<int>(column);
    for (qsizetype row = 1; row <= length; ++row) {
        std::array<int, maximum_fuzzy_length + 1> current;
        current.fill(limit + 1);
        if (row <= limit)
            current[0] = static_cast<int>(row);
        auto best = limit + 1;
        const auto first = qMax(qsizetype(1), row - limit);
        const auto last = qMin(candidate_length, row + limit);
        for (auto column = first; column <= last; ++column) {
            const auto substitution = previous[column - 1] + (query[row - 1] != candidate[column - 1]);
            auto distance = qMin(substitution, qMin(previous[column] + 1, current[column - 1] + 1));
            if (row > 1 && column > 1 && query[row - 1] == candidate[column - 2] &&
                query[row - 2] == candidate[column - 1])
                distance = qMin(distance, previous_previous[column - 2] + 1);
            current[column] = distance;
            best = qMin(best, distance);
        }
        if (best > limit)
            return limit + 1;
        previous_previous = previous;
        previous = current;
    }
    return previous[candidate_length];
}

int fuzzy_field_rank(const QString &query, const SearchQuery::SearchField &field, const int limit) {
    auto best = typo_distance(query, field.text, limit) * rank_stride;
    const auto word_count = qMin(field.words.size(), maximum_fuzzy_words);
    qsizetype position = 0;
    for (qsizetype index = 0; index < word_count; ++index) {
        position = field.text.indexOf(field.words[index], position);
        const auto distance = typo_distance(query, field.words[index], limit);
        best = qMin(best, distance * rank_stride + position_rank(position));
        position += field.words[index].size();
    }
    return best;
}
}

SearchQuery::SearchQuery(const QString &text) {
    QStringList tags;
    const auto names = search_query::without_tags(normalized_search(text), &tags).split(' ', Qt::SkipEmptyParts);
    for (const auto &word : tags) {
        if (word == "#" || word == "-#")
            incomplete_tag = true;
        else if (word.startsWith("-#"))
            excluded_tags.append(word.mid(2));
        else
            required_tags.append(word.mid(1));
    }
    for (const auto &word : names) {
        const auto maximum_distance = word.size() < 4 || word.size() > maximum_fuzzy_length ? 0
                                      : word.size() < 6                                     ? 1
                                                                                            : 2;
        terms.append({word, search_query::switch_layout(word), maximum_distance});
    }
    phrase = names.join(' ');
    alternate_phrase = search_query::switch_layout(phrase);
    abbreviations_enabled =
        phrase.size() >= 2 && phrase.size() <= maximum_fuzzy_length &&
        std::all_of(phrase.begin(), phrase.end(), [](const QChar character) { return character.isLetterOrNumber(); });
}

SearchQuery::SearchableData SearchQuery::prepare(const QString &name, const QString &file_name, const QStringList &tags,
                                                 const QStringList &aliases) {
    SearchableData data;
    data.names.reserve(aliases.size() + 1);
    data.names.append(prepare_field(name));
    for (const auto &alias : aliases)
        data.names.append(prepare_field(alias));
    data.file_name = prepare_field(file_name);
    data.tags.reserve(tags.size());
    for (const auto &tag : tags)
        data.tags.append(normalized_search(tag));
    return data;
}

QString SearchQuery::tag_hint(const QStringList &known_tags) const {
    if (incomplete_tag)
        return QCoreApplication::translate("Fora.Deck", "Enter a tag name after # or -#.");
    QStringList unknown;
    for (const auto &tag : required_tags + excluded_tags) {
        bool found = false;
        for (const auto &known : known_tags)
            found |= normalized_search(known) == tag;
        if (!found && !unknown.contains(tag))
            unknown.append(tag);
    }
    return unknown.isEmpty() ? QString{}
                             : QCoreApplication::translate("Fora.Deck", "Unknown tags: %1").arg(unknown.join(", "));
}

namespace {
QString transform_tags(const QString &text, const auto &replace) {
    if (!text.contains('#'))
        return text;
    static const QRegularExpression token("(?<!\\S)(-?#)(\\S*)", QRegularExpression::UseUnicodePropertiesOption);
    const auto visible = visible_syntax(text);
    auto matches = token.globalMatch(text);
    QString result;
    qsizetype position = 0;
    while (matches.hasNext()) {
        const auto match = matches.next();
        if (visible.at(match.capturedStart()) == '_')
            continue;
        result += text.mid(position, match.capturedStart() - position);
        result += replace(match);
        position = match.capturedEnd();
    }
    return result + text.mid(position);
}
}

QString search_query::without_tags(const QString &text, QStringList *tags) {
    return transform_tags(text, [tags](const auto &match) {
        if (tags)
            tags->append(match.captured());
        return QString{};
    });
}

QString search_query::rewrite_tag(const QString &text, const QString &old_name, const QString &new_name) {
    const auto previous = normalized_search(old_name);
    return transform_tags(text, [&](const auto &match) {
        if (normalized_search(match.captured(2)) != previous)
            return match.captured();
        return new_name.isEmpty() ? QString{} : match.captured(1) + new_name;
    });
}

int SearchQuery::rank(const QString &name, const QString &file_name, const QStringList &tags,
                      const QStringList &aliases) const {
    return rank(prepare(name, file_name, tags, aliases));
}

int SearchQuery::rank(const SearchableData &data, const bool suggestions) const {
    if (incomplete_tag)
        return -1;
    for (const auto &tag : required_tags)
        if (!data.tags.contains(tag))
            return -1;
    for (const auto &tag : excluded_tags)
        if (data.tags.contains(tag))
            return -1;
    if (terms.isEmpty())
        return 0;
    const auto any_field = [&data](const auto &matches) {
        return matches(data.file_name) || std::any_of(data.names.begin(), data.names.end(), matches);
    };
    if (!data.names.isEmpty()) {
        if (data.names.front().text == phrase)
            return 0;
        if (data.names.front().text == alternate_phrase)
            return 1;
    }
    int direct_rank = 0;
    bool all_direct = true;
    for (const auto &term : terms) {
        auto best = data.names.isEmpty() ? -1 : substring_rank(term.literal, term.alternate, data.names.front());
        // A filename or alias must not move an existing title match to an earlier position.
        if (best < 0) {
            const auto consider = [&term, &best](const auto &field) {
                const auto rank = substring_rank(term.literal, term.alternate, field);
                if (rank >= 0 && (best < 0 || rank < best))
                    best = rank;
            };
            consider(data.file_name);
            for (qsizetype index = 1; index < data.names.size(); ++index)
                consider(data.names[index]);
        }
        if (best < 0) {
            all_direct = false;
            break;
        }
        direct_rank = qMax(direct_rank, best);
    }
    if (all_direct)
        return direct_rank;
    if (!suggestions)
        return -1;
    if (abbreviations_enabled && any_field([this](const auto &field) {
            return abbreviation_match(phrase, field) || abbreviation_match(alternate_phrase, field);
        }))
        return abbreviation_rank;
    int suggestion_rank = 0;
    for (const auto &term : terms) {
        if (any_field([&term](const auto &field) {
                return field.text.contains(term.literal) || field.text.contains(term.alternate);
            }))
            continue;
        if (term.maximum_distance == 0)
            return -1;
        auto best = (term.maximum_distance + 1) * rank_stride;
        const auto consider = [&term, &best](const auto &field) {
            best = qMin(best, fuzzy_field_rank(term.literal, field, term.maximum_distance));
            if (term.alternate != term.literal)
                best = qMin(best, fuzzy_field_rank(term.alternate, field, term.maximum_distance) + 1);
        };
        if (!data.names.isEmpty())
            consider(data.names.front());
        const auto title_rank = best;
        consider(data.file_name);
        for (qsizetype index = 1; index < data.names.size(); ++index)
            consider(data.names[index]);
        // Prefer fewer edits in any field, then use the displayed title's position when equally close.
        if (title_rank / rank_stride == best / rank_stride)
            best = title_rank;
        if (best / rank_stride > term.maximum_distance)
            return -1;
        suggestion_rank = qMax(suggestion_rank, best);
    }
    return fuzzy_rank + suggestion_rank;
}

bool SearchQuery::accepts_rank(const int rank, const int best_rank) {
    if (rank < 0 || best_rank < 0)
        return false;
    // Typo suggestions are a fallback, limited to the closest available edit distance.
    return best_rank < fuzzy_rank ? rank < fuzzy_rank : rank / rank_stride == best_rank / rank_stride;
}

bool search_query::is_path(const QString &text) {
    auto value = text.trimmed();
    if (value.startsWith('"'))
        value.remove(0, 1);
    return value.startsWith('/') || value.startsWith('\\') || value.startsWith('~') || value.startsWith('%') ||
           value.startsWith("./") || value.startsWith("../") || value.startsWith(".\\") || value.startsWith("..\\") ||
           value.startsWith('$') || (value.size() >= 2 && value[0].isLetter() && value[1] == ':');
}

QString search_query::expanded_path(const QString &text) {
    auto value = text.trimmed();
    if (value.startsWith('"'))
        value.remove(0, 1);
    if (value.endsWith('"'))
        value.chop(1);
    if (value == "~" || value.startsWith("~/") || value.startsWith("~\\"))
        value.replace(0, 1, QDir::homePath());
    const QRegularExpression variable(
        "%([A-Za-z_][A-Za-z_0-9]*)%|\\$\\{([A-Za-z_][A-Za-z_0-9]*)\\}|\\$([A-Za-z_][A-Za-z_0-9]*)");
    auto matches = variable.globalMatch(value);
    QString result;
    qsizetype position = 0;
    while (matches.hasNext()) {
        const auto match = matches.next();
        result += value.mid(position, match.capturedStart() - position);
        auto name = match.captured(1) + match.captured(2) + match.captured(3);
        result += qEnvironmentVariableIsSet(name.toLatin1().constData())
                      ? qEnvironmentVariable(name.toLatin1().constData())
                      : match.captured();
        position = match.capturedEnd();
    }
    result += value.mid(position);
    return QDir::fromNativeSeparators(result);
}

namespace {
class Calculator {
    QString text;
    qsizetype position = 0;
    int depth = 0;
    bool valid = true;

    void spaces() {
        while (position < text.size() && text[position].isSpace())
            ++position;
    }
    bool take(const QChar character) {
        spaces();
        if (position < text.size() && text[position] == character) {
            ++position;
            return true;
        }
        return false;
    }
    double expression() {
        auto value = product();
        while (valid) {
            if (take('+'))
                value += product();
            else if (take('-'))
                value -= product();
            else
                break;
            valid &= std::isfinite(value);
        }
        return value;
    }
    double product() {
        auto value = unary();
        while (valid) {
            if (take('*'))
                value *= unary();
            else if (take('/')) {
                const auto divisor = unary();
                valid &= divisor != 0;
                if (valid)
                    value /= divisor;
            } else if (take('%')) {
                const auto divisor = unary();
                valid &= divisor != 0;
                if (valid)
                    value = std::fmod(value, divisor);
            } else
                break;
            valid &= std::isfinite(value);
        }
        return value;
    }
    double unary() {
        if (++depth > 64) {
            valid = false;
            --depth;
            return 0;
        }
        double value;
        if (take('+'))
            value = unary();
        else if (take('-'))
            value = -unary();
        else if (take(QChar(0x221a)))
            value = std::sqrt(unary());
        else {
            value = primary();
            valid &= std::isfinite(value);
            if (take('^'))
                value = std::pow(value, unary());
        }
        valid &= std::isfinite(value);
        --depth;
        return value;
    }
    double primary() {
        spaces();
        if (text.mid(position, 4) == "sqrt") {
            position += 4;
            if (!take('(')) {
                valid = false;
                return 0;
            }
            const auto value = expression();
            valid &= take(')');
            return std::sqrt(value);
        }
        if (take('(')) {
            const auto value = expression();
            valid &= take(')');
            return value;
        }
        spaces();
        const auto start = position;
        while (position < text.size() && (text[position].isDigit() || text[position] == '.'))
            ++position;
        if (position < text.size() && text[position] == 'e') {
            ++position;
            if (position < text.size() && (text[position] == '+' || text[position] == '-'))
                ++position;
            while (position < text.size() && text[position].isDigit())
                ++position;
        }
        bool number_valid = false;
        const auto value = text.mid(start, position - start).toDouble(&number_valid);
        valid &= number_valid;
        return value;
    }

public:
    explicit Calculator(QString text) : text(std::move(text)) {}
    std::optional<double> run() {
        const auto value = expression();
        spaces();
        if (!valid || position != text.size() || !std::isfinite(value))
            return {};
        return value == 0 ? 0 : value;
    }
};
}

search_query::calculation search_query::calculate(const QString &text) {
    auto value = text.trimmed().toLower();
    if (value.isEmpty() || value.size() > 1024)
        return {};
    // Order and invoice numbers are common search terms, including grouped digits.
    if (std::ranges::all_of(value, [](QChar c) { return c.isDigit() || c.isSpace(); }))
        return {};
    value.replace(',', '.').replace(QChar(0x00d7), '*').replace(QChar(0x00f7), '/').replace("**", "^");
    auto remaining = value;
    remaining.remove("sqrt");
    static const QRegularExpression permitted(QStringLiteral("^[0-9e.\\s+*/%()^√-]+$"));
    static const QRegularExpression digit("[0-9]");
    if (!permitted.match(remaining).hasMatch() || !digit.match(remaining).hasMatch())
        return {};
    return {true, Calculator(value).run()};
}
