#include <algorithm>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QPointer>
#include <QRegularExpression>
#include <QtConcurrent/QtConcurrentRun>
#include <QUrl>

#include "ArchiveStorage.h"
#include "ContentDocuments.h"
#include "DocumentReview.h"
#include "PathHelpers.h"

namespace {
using namespace document_review;
constexpr auto unicode = QRegularExpression::UseUnicodePropertiesOption | QRegularExpression::CaseInsensitiveOption;

QString normalized(QString value) {
    return value.normalized(QString::NormalizationForm_C).toCaseFolded().replace(u'ё', u'е').simplified();
}

const QRegularExpression &type_pattern() {
    static const QRegularExpression pattern(
        R"((?<![\p{L}\d])(?:(?<invoice>сч[её]т(?:а|у|ом|ов|ы)?(?:-фактур[а-я]?)?|invoices?|bills?)|)"
        R"((?<contract>договор(?:а|у|ом|ы|ов|е)?|contracts?|agreements?)|)"
        R"((?<acceptance>акт(?:а|у|ом|ы|ов|е)?|acceptance(?: certificate)?|certificates?)|)"
        R"((?<report>отч[её]т(?:а|у|ом|ы|ов|е)?|reports?)|(?<order>заказ(?:а|у|ом|ы|ов|е)?|orders?))(?![\p{L}]))",
        unicode);
    return pattern;
}

kind type_of(const QRegularExpressionMatch &hit) {
    if (!hit.hasMatch())
        return kind::other;
    if (hit.capturedLength("invoice") > 0)
        return kind::invoice;
    if (hit.capturedLength("contract") > 0)
        return kind::contract;
    if (hit.capturedLength("acceptance") > 0)
        return kind::acceptance;
    if (hit.capturedLength("report") > 0)
        return kind::report;
    if (hit.capturedLength("order") > 0)
        return kind::order;
    return kind::other;
}

bool type_only(const QString &key) {
    return !key.isEmpty() && type_pattern().match(key).capturedLength() == key.size();
}

qsizetype optional_yo(const QString &key) {
    if (!type_only(key))
        return -1;
    const auto value = normalized(key);
    if (value.startsWith("счет"))
        return 2;
    if (value.startsWith("отчет"))
        return 3;
    return -1;
}

const QRegularExpression &number_pattern() {
    static const QRegularExpression pattern(
        R"((?<![\p{L}\d])(?<ref>(?:\p{L}{1,14}[\p{Pd}/]?)?\d{1,32}(?:(?:[\p{Pd}.]|\h*/\h*)[\p{L}\d]{1,24}){0,4}\p{L}{0,5}))"
        R"((?![\p{L}\d]|[\p{Pd}/.][\p{L}\d]|\s*/\s*[\p{L}\d]))",
        unicode);
    return pattern;
}

QString number_text(QString value) {
    static const QRegularExpression spaced_slash(R"(\h*/\h*)");
    static const QRegularExpression dash(R"(\p{Pd})");
    return value.replace(spaced_slash, "/").replace(dash, "-");
}

QRegularExpression reference_expression(const QString &key) {
    // Let FTS choose the same sequence of words, then compare the complete printed reference.
    // Punctuation in an ordinary quoted file search remains literal.
    QString expression;
    const auto value = number_text(key);
    for (const auto ch : value) {
        if (ch == '-')
            expression += R"(\p{Pd})";
        else if (ch == '/')
            expression += R"(\h*/\h*)";
        else if (ch.isSpace())
            expression += R"(\s+)";
        else
            expression += QRegularExpression::escape(QString(ch));
    }
    // The full reference may occur after a longer number containing the same digits.
    if (number_pattern().match(value).capturedLength() == value.size())
        expression = R"((?<![\p{L}\d]))" + expression + R"((?![\p{L}\d]|[\p{Pd}/.][\p{L}\d]|\h*/\h*[\p{L}\d]))";
    else if (type_only(value))
        expression = R"((?<![\p{L}\d]))" + expression + R"((?!\p{L}))";
    return QRegularExpression(expression, unicode);
}

const QRegularExpression &party_pattern() {
    static const QRegularExpression pattern(
        R"((?<![\p{L}\d])(?:(?<role>контрагент|заказчик|исполнитель|поставщик|покупатель|продавец|клиент|company|customer|vendor|client|supplier|buyer|seller)(?![\p{L}\d])[\h:=]*|(?=ооо|зао|пао|ао|ип)))"
        R"((?<form>ооо|зао|пао|ао|ип)?(?![\p{L}\d])[\h:=]*)"
        R"rx((?:[«"“](?<quoted>[^»"”\n]{1,96})[»"”]|(?<name>[\p{L}\d][\p{L}\d.-]{0,62})rx"
        R"((?:\h+(?!(?:ооо|зао|пао|ао|ип|инн|кпп|огрн|контрагент|заказчик|исполнитель|поставщик|покупатель|продавец|клиент|сч[её]т|договор|акт|заказ|от|по|пришлите|нужны|customer|vendor|client|supplier|buyer|seller|invoice|contract|order)\b)[\p{L}\d][\p{L}\d.-]{0,62}){0,5})))",
        unicode);
    return pattern;
}

struct party_details {
    QString name;
    QString role;
    QString form;
};

party_details read_party(const QRegularExpressionMatch &match) {
    auto role = normalized(match.captured("role"));
    if (role == "контрагент" || role == "company")
        role.clear();
    auto name = match.captured("quoted");
    if (name.isEmpty()) {
        name = match.captured("name");
        if (name.endsWith('.'))
            name.chop(1);
    }
    return {normalized(name), role, normalized(match.captured("form"))};
}

QVector<party_details> read_parties(const QString &text) {
    QVector<party_details> parties;
    auto matches = party_pattern().globalMatch(text);
    while (matches.hasNext())
        parties.append(read_party(matches.next()));
    return parties;
}

bool conflicting_roles(const QVector<party_details> &parties) {
    QHash<QString, QString> names;
    for (const auto &party : parties) {
        if (party.role.isEmpty())
            continue;
        const auto key = party.form + '\n' + party.name;
        if (names.contains(party.role) && names.value(party.role) != key)
            return true;
        names.insert(party.role, key);
    }
    return false;
}

enum class agreement { unknown, conflict, confirmed };

agreement match_party(const party_details &requested, const QVector<party_details> &parties) {
    if (requested.name.isEmpty())
        return agreement::confirmed;
    if (parties.isEmpty())
        return agreement::unknown;
    auto result = agreement::conflict;
    for (const auto &party : parties) {
        if (party.name != requested.name ||
            (!requested.form.isEmpty() && !party.form.isEmpty() && requested.form != party.form) ||
            (!requested.role.isEmpty() && !party.role.isEmpty() && requested.role != party.role))
            continue;
        if ((requested.form.isEmpty() || !party.form.isEmpty()) && (requested.role.isEmpty() || !party.role.isEmpty()))
            return agreement::confirmed;
        result = agreement::unknown;
    }
    return result;
}

QString identifier_after(const QString &label) {
    static const QRegularExpression identifier(
        R"(^[\s.:,\-]*(?:на оплату|выполненных работ|оказанных услуг)?[\s:.\-]*(?:№|#|номер|no\.?|number|n)?\s*)",
        unicode);
    static const QRegularExpression date(R"(^\d{1,4}[./\-]\d{1,2}[./\-]\d{1,4}(?!\d))");
    static const QRegularExpression continuation(R"(^\h*-\h*[\p{L}\d])");
    const auto prefix = identifier.match(label);
    const auto tail = number_text(label.mid(prefix.capturedEnd()));
    const auto number = number_pattern().match(tail);
    if (!number.hasMatch() || number.capturedStart() != 0 || date.match(tail).hasMatch() ||
        continuation.match(tail.mid(number.capturedEnd())).hasMatch())
        return {};
    const auto ref = normalized(number.captured());
    if (ref.size() == 4 && ref.toInt() >= 1900 && ref.toInt() <= 2099 && !prefix.captured().contains(u'№') &&
        !prefix.captured().contains('#'))
        return {};
    return ref;
}

bool heading_prefix(QString text) {
    // An email, list of attachments or reference to another document is not a document heading.
    static const QRegularExpression modifiers(
        R"(^(?:(?:годовой|коммерческий|предварительный|окончательный|финальный|итоговый|исправленный|налоговый|annual|commercial|tax|revised|final|signed|draft)\s*)*$)",
        unicode);
    return modifiers.match(text.remove(party_pattern()).trimmed()).hasMatch();
}

bool request_or_list(const QString &value, bool report_heading = false) {
    static const QRegularExpression request_words(
        R"((?<!\p{L})(?:пришли(?:те)?|прислать|прошу|просим|просьб\p{L}*|отправь(?:те)?|отправлять|отправить|пришл[её]м|вышли(?:те)?|выслать|)"
        R"(прикрепи(?:ть|те)?|приложи(?:ть|те)?|направь(?:те)?|направить|запрос|аннулирован\p{L}*|отмен[её]н\p{L}*|недействителен|)"
        R"(send|please|request|attach|cancelled|canceled|void)(?!\p{L}))",
        unicode);
    static const QRegularExpression need(
        R"((?<!\p{L})(?:нужен|нужн[аоы]|требу[ею]тся|отсутствует|need|needed|missing)(?!\p{L}))", unicode);
    const auto text = value.left(480).trimmed();
    // A report may describe missing items or needed work in its body. Still reject explicit
    // requests, cancellations and lists even when the subject looks like a standalone report.
    static const QRegularExpression line_break(R"([\r\n\f])");
    const auto first_break = report_heading ? text.indexOf(line_break) : -1;
    if (request_words.match(text).hasMatch() || need.match(first_break < 0 ? text : text.left(first_break)).hasMatch())
        return true;
    // A list can start with an apparently valid heading. Keep explicit references such as
    // "Invoice #19 for order #452", but never treat a second standalone title as proof.
    static const QRegularExpression separator(
        R"((?:[\n\r;,+]|\s(?:и|and))\s*(?:(?:исправленный|предварительный|итоговый|revised|corrected|draft|final)\s+)?)"
        R"($)",
        unicode);
    auto labels = type_pattern().globalMatch(text);
    if (labels.hasNext())
        labels.next();
    while (labels.hasNext())
        if (separator.match(text.left(labels.next().capturedStart())).hasMatch())
            return true;
    return false;
}

bool uncertain_status(const QString &text) {
    static const QRegularExpression uncertain(
        R"((?<!\p{L})(?:не\s*(?:подписан|утвержд[её]н|согласован|одобрен|финальн|действител|актуальн)\p{L}*|)"
        R"(подписание|согласование|на согласовании|отозван\p{L}*|аннулирован\p{L}*|отмен[её]н\p{L}*|замен[её]н\p{L}*|)"
        R"(не\s+(?:оплачивать|оплачивайте|для\s+оплаты)|ошибочно\s+выставлен\p{L}*|выставлен\p{L}*\s+ошибочно|)"
        R"((?:not\s+|un)(?:signed|approved|final)|cancell?ed|void|superseded|revoked|pending approval|)"
        R"(invalid(?:ated)?|not\s+valid|do\s+not\s+pay|not\s+for\s+payment|issued\s+in\s+error|incorrectly\s+issued)(?!\p{L}))",
        unicode);
    return uncertain.match(text).hasMatch();
}

bool uncertain_edition(const QString &text) {
    static const QRegularExpression tentative(
        R"((?<!\p{L})(?:чернов\p{L}*|образец|проект|шаблон|взамен него|предварительный|draft|sample|template|wip)(?!\p{L}))",
        unicode);
    static const QRegularExpression list(R"((?:[,;+]|\bи\b|\band\b)\s*[№#]\s*[\p{L}\d])", unicode);
    static const QRegularExpression version(R"(\b(?:версия|редакция|revision|version)\s*[\d.]+)", unicode);
    if (text.size() >= 12000 || uncertain_status(text) || tentative.match(text).hasMatch() ||
        list.match(text.left(480)).hasMatch())
        return true;
    const auto first = version.match(text);
    if (first.hasMatch() && version.match(text, first.capturedEnd()).hasMatch())
        return true;
    // A single PDF can contain multiple revisions. Inspect later headings even outside the excerpt.
    auto titles = type_pattern().globalMatch(text);
    if (titles.hasNext())
        titles.next();
    while (titles.hasNext()) {
        const auto label = titles.next();
        const auto before = QStringView(text).first(label.capturedStart()).right(120);
        const auto boundary = std::max({before.lastIndexOf('\n'), before.lastIndexOf('\r'), before.lastIndexOf('\f')});
        if (boundary >= 0 && heading_prefix(before.sliced(boundary + 1).toString()) &&
            !identifier_after(text.mid(label.capturedEnd(), 160)).isEmpty())
            return true;
    }
    return false;
}

const QRegularExpression &order_link() {
    static const QRegularExpression pattern(R"(\b(?:(?:по|к)\s+заказу|for\s+order)\b)", unicode);
    return pattern;
}

bool direct_title(const QString &value, const request &item) {
    if (request_or_list(value))
        return false;
    const auto text = normalized(value).replace('_', ' ');
    const auto first = type_pattern().match(text);
    if (type_of(first) != item.type || !heading_prefix(text.left(first.capturedStart())))
        return false;
    auto tail = text.mid(first.capturedEnd(), 160);
    if (item.by_order) {
        // The invoice or contract has its own number. Only a separate, explicit order reference
        // can establish its membership in the requested set.
        const auto link = order_link().match(tail);
        if (!link.hasMatch() || type_pattern().match(tail.left(link.capturedStart())).hasMatch() ||
            order_link().match(tail, link.capturedEnd()).hasMatch())
            return false;
        tail.remove(0, link.capturedEnd());
    }
    return identifier_after(tail) == normalized(number_text(item.key));
}

bool conflicting_title(const QString &title, const QString &body, kind type, const QVector<party_details> &parties) {
    const auto label = type_pattern().match(title);
    if (label.hasMatch()) {
        if (type_of(label) != type)
            return true;
        const auto number = identifier_after(title.mid(label.capturedEnd()));
        const auto heading = type_pattern().match(body);
        if (!number.isEmpty() && heading.hasMatch() && number != identifier_after(body.mid(heading.capturedEnd())))
            return true;
    }
    return conflicting_roles(parties) || std::ranges::any_of(read_parties(title), [&](const auto &party) {
               return match_party(party, parties) != agreement::confirmed;
           });
}

QStringList order_requests(const QString &line) {
    static const QRegularExpression list(
        R"(^(?:(?<ru>по\s+заказу)|(?:for\s+)?order)\s*[№#]?\s*([^\s:,]{1,96}))"
        R"((?:\s*:|,?\s+(?:нужны?|нужен|пришлите|(?:please\s+)?send(?:\s+the)?)\s*:?)\s*(.+?)[.!]?$)",
        unicode);
    static const QRegularExpression separator(R"(\s*,\s*(?:(?:и|and)\s+)?|\s+(?:и|and)\s+)", unicode);
    const auto set = list.match(line);
    if (!set.hasMatch())
        return {};
    const auto number = set.captured(2);
    if (identifier_after('#' + number) != normalized(number_text(number)))
        return {};
    const auto suffix =
        (set.capturedLength("ru") > 0 ? QStringLiteral(" по заказу №") : QStringLiteral(" for order #")) + number;
    QStringList requests;
    for (auto part : set.captured(3).split(separator)) {
        part = part.trimmed();
        const auto label = type_pattern().match(part);
        if (!label.hasMatch() || label.captured() != part || type_of(label) == kind::order)
            return {};
        part[0] = part.at(0).toUpper();
        requests.append(part + suffix);
    }
    return requests;
}
}

QStringList document_review::split_list(const QString &text) {
    static const QRegularExpression divider(R"([\r\n;]+)");
    static const QRegularExpression prefix(
        R"(^\s*(?:(?:[-•*–—]|\d{1,2}[.)])\s+)?(?:(?:пожалуйста[,]?\s*)?(?:пришли(?:те)?|отправь(?:те)?|приложи(?:те)?|нужен|нужн[аоы]|вышли(?:те)?|прикрепи(?:те)?|(?:please\s+)?(?:send|attach|include))\s*[:,]?\s+)?(?:пожалуйста[,]?\s+)?)",
        unicode);
    QStringList lines;
    for (auto line : text.split(divider, Qt::SkipEmptyParts)) {
        line = line.trimmed().remove(prefix).trimmed();
        const auto order = line.size() <= 256 ? order_requests(line) : QStringList{};
        if (!order.isEmpty())
            lines.append(order);
        else if (!line.isEmpty())
            lines.append(line);
    }
    return lines;
}

document_review::kind document_review::document_kind(const QString &text) {
    return type_of(type_pattern().match(text));
}

QString document_review::counterparty(const QString &text) {
    return read_party(party_pattern().match(text)).name;
}

bool document_review::has_reference(const QString &text, const QString &number) {
    if (number.isEmpty())
        return false;
    const auto key = normalized(number_text(number));
    auto matches = number_pattern().globalMatch(number_text(text));
    while (matches.hasNext())
        if (normalized(matches.next().captured()) == key)
            return true;
    return false;
}

document_review::request document_review::parse(const QString &text) {
    request item;
    item.text = text.trimmed();
    auto line = item.text;
    if ((line.startsWith('"') && line.endsWith('"')) || (line.startsWith(u'«') && line.endsWith(u'»')))
        line = line.mid(1, line.size() - 2);
    const QFileInfo file(line);
    if (!line.contains('/') && !line.contains('\\') && FileManager::supports_file_extension(file.suffix().toLower())) {
        item.file_name = true;
        item.key = line;
        return item;
    }
    item.text = item.text.simplified();
    line = line.simplified();
    const auto company = party_pattern().match(line);
    if (company.hasMatch()) {
        const auto details = read_party(company);
        item.party = details.name;
        item.party_form = details.form;
        item.party_role = details.role;
        line.remove(company.capturedStart(), company.capturedLength());
    }
    const auto type = type_pattern().match(line);
    item.type = type_of(type);
    if (type.hasMatch() && item.type != kind::order) {
        const auto link = order_link().match(line, type.capturedEnd());
        if (link.hasMatch() &&
            line.mid(type.capturedEnd(), link.capturedStart() - type.capturedEnd()).trimmed().isEmpty()) {
            item.by_order = true;
            line.remove(link.capturedStart(), link.capturedLength());
        }
    }
    const bool multiple_types = type.hasMatch() && type_pattern().match(line, type.capturedEnd()).hasMatch();
    // Otherwise an attached hyphen (Invoice-452) can be mistaken for part of the identifier.
    if (type.hasMatch())
        line.replace(type.capturedStart(), type.capturedLength(), " ");
    const auto reference = number_pattern().match(line);
    static const QRegularExpression qualifiers(
        R"((?<!\p{L})(?:на оплату|выполненных работ|оказанных услуг|номер|no|number|n|для|for)(?!\p{L})|[\s.№:#,!?«»"()\-])",
        unicode);
    if (reference.hasMatch()) {
        item.key = reference.captured();
        auto remainder = line;
        remainder.remove(reference.capturedStart(), reference.capturedLength());
        remainder.remove(type_pattern());
        remainder.remove(qualifiers);
        item.uncertain = !remainder.isEmpty() || item.type == kind::other || multiple_types;
    } else {
        // A type can be the only search term after removing the requested party.
        // Keep it searchable but never confirm a particular document by type alone.
        const auto remainder = QString(line).remove(qualifiers).toCaseFolded();
        const bool bare = remainder.isEmpty() || remainder == "the" || remainder == "a" || remainder == "an";
        item.key = type.hasMatch() && !multiple_types && bare ? type.captured() : line.trimmed();
        item.uncertain = true;
    }
    return item;
}

document_review::status document_review::result::state() const {
    if (choices.isEmpty())
        return status::missing;
    if (limited || choices.size() > 1 || !choices.front().exact)
        return status::options;
    return status::found;
}

bool document_review::partial_index(const FileManager &files, bool include_text) {
    if (files.indexing_names() || files.sources().isEmpty() ||
        std::ranges::any_of(files.sources(), [](const auto &source) {
            return source.state != "complete" || !source.unavailable_directories.isEmpty();
        }))
        return true;
    return include_text && files.content_available() &&
           (files.indexing_contents() || files.content_paused() || files.background_paused() ||
            !files.content_error().isEmpty() || files.analysis_progress().quota_reached ||
            files.analysis_progress().skipped > 0);
}

QString document_review::name_query(const QString &number) {
    // Let the name index retrieve both spellings. evaluate() checks the full type afterwards.
    if (const auto letter = optional_yo(number); letter >= 0)
        return '*' + QString(number).replace(letter, 1, "?") + '*';
    // A filename can contain a typographic dash. Check its full reference in evaluate/describe.
    static const QRegularExpression separator(R"([\p{Pd}/.]+)");
    if (!number_pattern().match(number).hasMatch())
        return number;
    QString longest;
    for (const auto &part : number_text(number).split(separator, Qt::SkipEmptyParts))
        if (part.size() > longest.size() && std::ranges::any_of(part, [](QChar ch) { return ch.isDigit(); }))
            longest = part;
    return longest.isEmpty() ? number : longest;
}

void document_review::search_reference(const FileManager &files, const QString &key, QObject *receiver,
                                       const std::shared_ptr<std::atomic<quint64>> &revision, bool checklist, int limit,
                                       std::function<void(indexed_matches)> completed) {
    auto area = files.analysis_scope();
    if (!files.content_available())
        area.roots.clear();
    area.features.ocr &= checklist;
    area.features.speech_model.clear();
    area.features.photos = area.features.video = false;
    const auto expected = revision->load();
    auto *watcher = new QFutureWatcher<indexed_matches>(receiver);
    auto active = std::make_shared<std::atomic_bool>(true);
    QObject::connect(&files, &FileManager::configuration_changed, watcher, [active] { active->store(false); });
    QObject::connect(watcher, &QObject::destroyed, [active] { active->store(false); });
    const auto cancelled = [revision, expected, active] { return !active->load() || revision->load() != expected; };
    QObject::connect(watcher, &QFutureWatcherBase::finished, receiver,
                     [watcher, cancelled, owner = QPointer(&files), completed = std::move(completed)] {
                         watcher->deleteLater();
                         if (!owner || cancelled())
                             return;
                         auto matches = watcher->result();
                         for (auto &file : matches.files) {
                             file.saved =
                                 owner->saved_path_keys().contains(FileManager::saved_path_identity(file.path));
                             file.favorite = owner->is_favorite(file.path);
                             file.tags = owner->tags_for(file.path);
                         }
                         completed(std::move(matches));
                     });
    watcher->setFuture(QtConcurrent::run([area = std::move(area), key, cancelled, checklist, limit] {
        indexed_matches result;
        if (area.roots.isEmpty() || key.isEmpty() || limit <= 0)
            return result;
        content_index::text_filter check;
        if (checklist)
            check.inspect = [&](const file_match &file, QStringView text) {
                result.beginnings.insert(file.path, text.left(12000).toString());
            };
        try {
            // SQLite's Unicode tokenizer keeps е and ё separate. Share the result limit
            // across both spellings and keep the original spelling in each quotation.
            QStringList terms{key};
            if (const auto letter = optional_yo(key); checklist && letter >= 0) {
                auto other = key.toCaseFolded();
                other[letter] = other.at(letter) == u'ё' ? u'е' : u'ё';
                terms.append(other);
            }
            for (const auto &term : std::as_const(terms)) {
                if (cancelled() || result.files.size() >= limit)
                    break;
                check.literal = reference_expression(term);
                result.files.append(content_index::find(
                    area, {}, 0, limit - int(result.files.size()),
                    [&](const file_match &file) { return !result.beginnings.contains(file.path); }, cancelled,
                    '"' + term + '"', &check));
            }
            result.limited = check.incomplete || result.files.size() >= limit;
        } catch (const std::exception &) {
            result.limited = true;
        }
        return result;
    }));
}

document_review::result document_review::evaluate(const request &item, const QVector<file_match> &names,
                                                  const QVector<file_match> &contents, bool limited,
                                                  const QHash<QString, QString> &beginnings) {
    result output{item, {}, limited || names.size() >= max_hits || contents.size() >= max_hits};
    if (item.key.isEmpty())
        return output;
    QHash<QString, qsizetype> positions;
    const bool numbered = !item.file_name && number_pattern().match(item.key).hasMatch();
    const bool by_type = !item.file_name && item.type != kind::other && type_only(item.key);
    const auto consider = [&](const file_match &file, bool name) {
        if (!file.available || file.path.isEmpty()) {
            output.limited = true;
            return;
        }
        const auto title = QFileInfo(file.name).completeBaseName().replace('_', ' ');
        const auto evidence = name ? title : file.context.isEmpty() ? file.excerpt : file.context;
        if (evidence.isEmpty())
            return;
        const bool same_name = item.file_name && name && item.key.compare(file.name, path_case_sensitivity) == 0;
        if (item.file_name && !same_name)
            return;
        const bool direct = numbered && item.type != kind::other && direct_title(evidence, item);
        if (!same_name && !direct &&
            !(numbered ? has_reference(evidence, item.key) : normalized(evidence).contains(normalized(item.key))))
            return;
        if (item.by_order && !order_link().match(evidence).hasMatch())
            return;
        const auto text = name && !by_type ? evidence : beginnings.value(file.path, evidence);
        // A word in a longer name or a reference in another document is not a title.
        if (by_type && (document_kind(evidence) != item.type || document_kind(text) != item.type ||
                        request_or_list(text, item.type == kind::report)))
            return;
        const auto body = read_parties(text);
        const auto parties = match_party({item.party, item.party_role, item.party_form}, body);
        if (parties == agreement::conflict)
            return;
        // An invoice can quote a contract number and vice versa. A secondary reference is never proof.
        if (numbered && item.type != kind::other && !direct) {
            const auto type = document_kind(evidence);
            if (type != kind::other && type != item.type)
                return;
        }
        // An explicitly requested full filename can stand on its own. For a numbered request a
        // suggestive name is only a candidate, even when the file has no searchable text layer.
        const bool exact = same_name || (!name && direct && !item.uncertain && parties == agreement::confirmed &&
                                         (text == evidence || direct_title(text, item)) && !uncertain_edition(text) &&
                                         !uncertain_edition(title) && !conflicting_title(title, text, item.type, body));
        const auto key = normalized_path(file.path);
        const auto found = positions.constFind(key);
        if (found != positions.cend()) {
            auto &previous = output.choices[*found];
            if (exact || !previous.exact)
                previous = {file, exact, name};
            return;
        }
        positions.insert(key, output.choices.size());
        output.choices.append({file, exact, name});
    };
    for (const auto &hit : names)
        consider(hit, true);
    for (const auto &hit : contents)
        consider(hit, false);
    std::ranges::stable_sort(output.choices, [](const auto &left, const auto &right) {
        if (left.exact != right.exact)
            return left.exact;
        return left.file.path < right.file.path;
    });
    return output;
}

namespace {
const QRegularExpression &report_title() {
    static const QRegularExpression pattern(R"((?<!\p{L})(?:отч[её]т(?:ность|ности|ы|а)?|reports?)(?!\p{L}))", unicode);
    return pattern;
}

QStringList review_lines(const QString &text) {
    // Limit both the number and length of lines. A large, unwrapped export should not block other searches.
    QStringList result;
    for (const auto &line : text.left(12000).split(QRegularExpression(R"([\n\r\f]+)"), Qt::SkipEmptyParts)) {
        auto trimmed = line.left(480).simplified();
        if (!trimmed.isEmpty())
            result.append(trimmed);
        if (result.size() == 120)
            break;
    }
    return result;
}

QString name_words(const QString &name) {
    return QFileInfo(name)
        .completeBaseName()
        .replace('_', ' ')
        .replace(QRegularExpression(R"(\s*[-–—]\s*(?!\d{2}\b))"), " ")
        .simplified();
}

QString evidence_near(const QString &line, qsizetype position, qsizetype width) {
    if (line.size() <= width)
        return line;
    // Keep the label, its number or year, and a little context even late in a long line.
    auto start = qBound<qsizetype>(0, position - 40, line.size() - width);
    auto end = start + width;
    if (start > 0 && line.at(start).isLowSurrogate())
        --start;
    if (end < line.size() && line.at(end).isLowSurrogate())
        --end;
    auto quote = line.mid(start, end - start);
    if (start)
        quote.prepend(u'…');
    if (end < line.size())
        quote.append(u'…');
    return quote;
}

edition version_of(const QString &text) {
    static const QRegularExpression signed_document(
        R"((?<!\p{L})(?:подписан(?:а|о|ы|н(?:ый|ая|ое|ые))?|signed)(?!\p{L}))", unicode);
    static const QRegularExpression final(
        R"((?<!\p{L})(?:итог(?:ов(?:ый|ая|ое|ые))?(?!\s+сумм)|финал\p{L}*|окончательн\p{L}*|)"
        R"((?:утвержд[её]н|одобрен|согласован)(?:а|о|ы|н(?:ый|ая|ое|ые))?|утверждаю|final|approved)(?!\p{L}))",
        unicode);
    static const QRegularExpression corrected(
        R"((?<!\p{L})(?:исправ\p{L}*|корректиров\p{L}*|ревизия|версия|редакция|revised|revision|corrected|v\d+)(?!\p{L}))",
        unicode);
    // A project name describes the subject, not a document edition.
    static const QRegularExpression draft(
        R"((?<!\p{L})(?:чернов\p{L}*|проект\s+(?:отч[её]та|договора|сч[её]та|акта|заказа)|draft|wip)(?!\p{L}))",
        unicode);
    if (signed_document.match(text).hasMatch())
        return edition::signed_document;
    if (final.match(text).hasMatch())
        return edition::final;
    if (corrected.match(text).hasMatch())
        return edition::corrected;
    if (draft.match(text).hasMatch())
        return edition::draft;
    return edition::unknown;
}
}

document_review::period document_review::reporting_period(const QString &name, const QString &text) {
    static const QRegularExpression title(
        R"((?<!\p{L})(?:отч[её]т(?:ность|ности)?|отч[её]тный период|за отч[её]тный год|reports?|reporting period|fiscal year|financial year)(?!\p{L}))"
        R"((?:\s+(?:о|об|по|on)\s+[\p{L}\h-]{1,60}?(?=\s+(?:за|for)\s))?)"
        R"([\s:,.\-]*(?:(?:за период|за|по итогам|for|year ended|fy)\s+)?)"
        R"((?:(?:[1234ivx]+[ -]?(?:квартал|кв\.|полугодие)|q[1-4]|январ[ья]|феврал[ья]|марта?|апрел[ья]|ма[йя]|июн[ья]|июл[ья]|августа?|сентябр[ья]|октябр[ья]|ноябр[ья]|декабр[ья]|)"
        R"(january|february|march|april|may|june|july|august|september|october|november|december)\s+)?)"
        R"(((?:19|20)\d{2})(?![\d\p{L}]|[.\s]\d{1,2}\b))",
        unicode);
    static const QRegularExpression preceding(
        R"((?<![\d./\p{Pd}])((?:19|20)\d{2})\s+(?:(?:annual|financial|годовой)\s+)?(?:report|отч[её]т)(?!\p{L}))",
        unicode);
    static const QRegularExpression comparison(
        R"((?:сравн\p{L}*|сопостав\p{L}*|по отношению к|относительно|compared|comparison|versus|vs\.?|change from)(?!\p{L}))",
        unicode);
    static const QRegularExpression year(R"((?<!\d)(?:19|20)\d{2}(?!\d))");
    static const QRegularExpression reference(
        R"((?:основани[ея]|приложени[ея]|см\.|согласно|направляем|по данным|в документе|ссылка на|базовый|предыдущий|)"
        R"((?:заменяет|использован|цитируем|источник)|attached|see|according to|based on|reference|previous|prior|source|replaces)[\s:.,«"“(\p{Pd}]*$)",
        unicode);
    static const QRegularExpression short_range(R"(^\h*[/\p{Pd}]\h*\d{1,2}\b)", unicode);
    static const QRegularExpression for_comparison(R"(\b(?:для|for)\s*$)", unicode);
    period result;
    const auto consider = [&](const QString &line, bool from_name) {
        const auto comparison_at = comparison.match(line);
        const auto subject = comparison_at.hasMatch() ? line.left(comparison_at.capturedStart()) : line;
        if (subject.isEmpty() || request_or_list(subject) ||
            (comparison_at.hasMatch() && for_comparison.match(subject).hasMatch()))
            return;
        auto found = title.match(subject);
        if (!found.hasMatch())
            found = preceding.match(subject);
        if (!found.hasMatch() || reference.match(subject.left(found.capturedStart())).hasMatch())
            return;
        const int value = found.captured(1).toInt();
        const auto source = evidence_near(line, found.capturedStart(), 220);
        if (short_range.match(subject.mid(found.capturedEnd())).hasMatch())
            result.conflict = true;
        auto years = year.globalMatch(subject);
        while (years.hasNext()) {
            if (years.next().captured().toInt() != value) {
                result.conflict = true;
                break;
            }
        }
        if (result.year && result.year != value) {
            result.conflict = true;
            if (result.evidence.size() < 240)
                result.evidence += " · " + source;
        } else if (result.evidence.isEmpty()) {
            result.evidence = source;
            result.year = value;
            result.from_name = from_name;
        }
    };
    // The title preview truncates long lines. A conflicting period anywhere in the
    // reviewed fragment must still prevent a cleanup suggestion.
    static const QRegularExpression line_break(R"([\n\r\f]+)");
    for (const auto &line : text.left(12000).split(line_break, Qt::SkipEmptyParts))
        consider(line.simplified(), false);
    consider(name_words(name), true);
    if (result.conflict)
        result.year = 0;
    return result;
}

document_review::description document_review::describe(const QString &name, const QString &text) {
    description info;
    const auto label = name_words(name);
    auto lines = review_lines(text);
    const auto heading = lines.value(0);
    info.type = document_kind(heading);
    if (info.type == kind::other)
        info.type = document_kind(label);
    const auto parties = read_parties(text.left(4000));
    if (request_or_list(text, document_kind(heading) == kind::report) ||
        (!heading.isEmpty() && info.type != kind::report &&
         conflicting_title(QFileInfo(name).completeBaseName().replace('_', ' '), heading, info.type, parties)))
        info.type = kind::other;
    else if (info.type == kind::other || info.type == kind::report) {
        info.reporting = reporting_period(name, text);
        if (info.reporting.year || info.reporting.conflict || report_title().match(heading).hasMatch())
            info.type = kind::report;
    }
    info.title = info.type != kind::other && document_kind(heading) == info.type ? heading : label;
    static const QRegularExpression tax_id(R"(\bинн\h*[:№]?\h*(\d{10}(?:\d{2})?)\b)", unicode);
    auto ids = tax_id.globalMatch(text.left(4000));
    while (ids.hasNext())
        info.tax_numbers.append(ids.next().captured(1));
    info.tax_numbers.removeDuplicates();
    info.tax_numbers.sort();
    if (!parties.isEmpty())
        info.party = parties.first().name;
    for (const auto &party : parties)
        info.party_identities.append(party.role + '\n' + party.form + '\n' + party.name);
    info.party_identities.removeDuplicates();
    info.party_identities.sort();
    info.version = version_of(heading + ' ' + label);
    const auto status_in_text = version_of(text.left(12000));
    if (status_in_text == edition::signed_document ||
        (status_in_text == edition::final && info.version != edition::signed_document))
        info.version = status_in_text;
    const auto contents = label + ' ' + text.left(12000);
    const bool unclear = uncertain_status(contents);
    if (unclear)
        info.version = edition::unknown;
    static const QRegularExpression restricted(
        R"((?:подпис|договор|контракт|кадров|зарплат|заработн\p{L}*\s+плат|штатн\p{L}*\s+расписан|рабоч\p{L}*\s+времен|сотрудник|работник|персональн\p{L}*\s+данн|)"
        R"(финанс|налог|бухгалтер|плат[её]ж|банк|сч[её]т|прибыл|убыт[ко]|выручк|баланс|доход|расход|бюджет|дивиденд|)"
        R"(оплат|преми[яийюе]|выплат|пособи|начислен|аудитор|срок хранени|итогов\p{L}*\s+сумм|\b(?:ндс|ндфл|фот|vat)\b|)"
        R"(personal|employee|contract|payroll|salary|wages|personnel|tax|invoice|financial|signed|banking|revenue|income|profit|losses|expenses|balance sheet|budget|audit|payment|retention period))",
        unicode);
    info.sensitive = unclear || text.size() >= 12000 || info.version == edition::final ||
                     info.version == edition::signed_document || restricted.match(contents).hasMatch();
    // Require a document label before the identifier. A date or a nearby directory alone cannot link two files.
    lines.append(QFileInfo(name).completeBaseName().replace('_', ' '));
    bool primary_seen = false;
    for (const auto &line : std::as_const(lines)) {
        auto types = type_pattern().globalMatch(line);
        while (types.hasNext() && info.references.size() < 20) {
            const auto type = types.next();
            const auto number = identifier_after(line.mid(type.capturedEnd()));
            const auto label_type = type_of(type);
            if (number.isEmpty() || std::ranges::any_of(info.references, [&](const reference &existing) {
                    return existing.type == label_type && existing.number == number;
                }))
                continue;
            const bool primary =
                !primary_seen && info.type == label_type && heading_prefix(line.left(type.capturedStart()));
            if (primary) {
                static const QRegularExpression date(R"(\bот\s+(\d{1,2})[./](\d{1,2})[./](\d{4})\b)", unicode);
                const auto issued = date.match(line, type.capturedEnd());
                if (issued.hasMatch() &&
                    !type_pattern()
                         .match(line.mid(type.capturedEnd(), issued.capturedStart() - type.capturedEnd()))
                         .hasMatch())
                    info.issued =
                        QDate(issued.captured(3).toInt(), issued.captured(2).toInt(), issued.captured(1).toInt());
            }
            info.references.append({label_type, number, evidence_near(line, type.capturedStart(), 240), primary});
            primary_seen |= primary;
        }
    }
    static const QRegularExpression editions(
        R"((?<!\p{L})(?:чернов\p{L}*|итог\p{L}*|финал\p{L}*|окончательн\p{L}*|подписан\p{L}*|исправ\p{L}*|редакция\s*\d*|версия\s*\d*|draft|final|signed|corrected|revised|v\d+)(?!\p{L}))",
        unicode);
    info.group_name = normalized(info.title)
                          .remove(editions)
                          .replace(QRegularExpression(R"([^\p{L}\d]+)", unicode), " ")
                          .simplified();
    return info;
}

document_review::relationship document_review::relate(const description &first, const description &second,
                                                      QString *common_reference, QString *evidence) {
    if (common_reference)
        common_reference->clear();
    if (evidence)
        evidence->clear();
    if (first.type == kind::other || second.type == kind::other ||
        (!first.tax_numbers.isEmpty() && !second.tax_numbers.isEmpty() && first.tax_numbers != second.tax_numbers) ||
        (!first.party_identities.isEmpty() && !second.party_identities.isEmpty() &&
         first.party_identities != second.party_identities))
        return relationship::unrelated;
    relationship result = relationship::unrelated;
    for (const auto &left : first.references)
        for (const auto &right : second.references) {
            if (left.type != right.type || left.number != right.number)
                continue;
            if (common_reference)
                *common_reference = right.number;
            if (evidence)
                *evidence = right.evidence;
            if (first.party.isEmpty() || second.party.isEmpty())
                return relationship::possible;
            // Two invoices can cite the same contract. Their own numbers identify editions.
            if (left.primary && right.primary) {
                // Counters can restart each year. Different dates or linked contracts need an explicit check.
                if (first.issued.isValid() && second.issued.isValid() && first.issued != second.issued)
                    return relationship::possible;
                for (const auto &a : first.references)
                    for (const auto &b : second.references)
                        if (!a.primary && !b.primary && a.type == b.type && a.number != b.number)
                            return relationship::possible;
                return relationship::revision;
            }
            result = relationship::related;
        }
    return result;
}

QString document_review::correction_key(const file_match &file) {
    const auto identity = normalized_path(file.path).toUtf8() + '\0' + file.volume_device.toUtf8() + '\0' +
                          QByteArray::number(file.size) + '/' + QByteArray::number(file.modified) + '/' +
                          QByteArray::number(file.revision);
    return "organizer/years/" +
           QString::fromLatin1(QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex());
}

namespace {
bool inside(const QString &path, const QString &parent) {
    if (parent.isEmpty())
        return false;
    const auto root = normalized_path(parent);
    return path == root || path.startsWith(root.endsWith('/') ? root : root + '/');
}

bool unchanged_document(const file_match &file) {
    const QFileInfo info(file.path);
    return file.available && file.size == info.size() && file.modified == info.lastModified().toMSecsSinceEpoch() &&
           (!file.revision || FileManager::file_revision(file.path) == file.revision) &&
           FileManager::can_open(file.path, file.volume_root, file.volume_device);
}
}

QVector<document_review::reviewed_document>
document_review::inspect(const QVector<file_match> &files, const content_scope &area,
                         const QVector<workspace_record> &workspaces, const QStringList &protected_folders,
                         const QString &downloads, const archive::control &job) {
    QVector<reviewed_document> results;
    for (const auto &file : files) {
        if (job.stopped())
            return {};
        if (!unchanged_document(file))
            continue;
        reviewed_document document;
        document.file = file;
        const auto text = content_index::document_text(area, file);
        document.indexed = !text.isEmpty();
        document.info = describe(file.name, text);
        const auto path = normalized_path(file.path);
        document.in_downloads = inside(path, downloads);
        document.protected_location =
            std::ranges::any_of(protected_folders, [&](const auto &root) { return inside(path, root); });
        for (const auto &workspace : workspaces)
            for (const auto &item : workspace.items)
                if ((item.kind == workspace_item_kind::file && normalized_path(item.target) == path) ||
                    (item.kind == workspace_item_kind::folder && inside(path, item.target)) ||
                    (item.kind == workspace_item_kind::url && inside(path, QUrl(item.target).toLocalFile()))) {
                    document.workspaces.append(workspace.name);
                    break;
                }
        results.append(std::move(document));
    }
    return results;
}

bool document_review::reviewed_document::review_extra_copy(int current_year) const {
    // Age and a newer edition are never sufficient. Only a separate, validated archived file can
    // support a suggestion, which still requires another check in the storage review.
    return file.available && in_downloads && indexed && !protected_location && !file.favorite && !file.saved &&
           workspaces.isEmpty() && !info.sensitive && info.type == kind::report && info.version == edition::draft &&
           info.reporting.year > 0 && info.reporting.year < current_year && !info.reporting.conflict && !copy.partial &&
           copy.state == copy_status::exact && copy.drives == archive::placement::different_drives;
}

QVector<document_review::copy_evidence> document_review::check_copies(const QVector<reviewed_document> &documents,
                                                                      const archive::folder &reference,
                                                                      const archive::control &job) {
    QVector<copy_evidence> result(documents.size());
    if (!archive::available(reference))
        return result;
    const auto inventory = archive::storage::scan(reference, job);
    QMultiHash<qint64, qsizetype> sizes;
    for (qsizetype i = 0; i < inventory.files.size(); ++i)
        if (inventory.files.at(i).original.valid())
            sizes.insert(inventory.files.at(i).original.size, i);
    QHash<qsizetype, QByteArray> cache;
    for (qsizetype i = 0; i < documents.size(); ++i) {
        if (job.stopped() || !archive::available(reference))
            return QVector<copy_evidence>(documents.size());
        const auto &file = documents.at(i).file;
        auto &copy = result[i];
        if (!unchanged_document(file) || inside(normalized_path(file.path), reference.path))
            continue;
        copy.original = archive::storage::inspect_file(file.path);
        if (!copy.original.valid() || copy.original.size != file.size)
            continue;
        copy.partial = inventory.partial;
        QByteArray fingerprint;
        for (const auto index : sizes.values(file.size)) {
            const auto &peer = inventory.files.at(index);
            if (job.stopped())
                return QVector<copy_evidence>(documents.size());
            if (peer.original.identity == copy.original.identity) {
                copy.partial = true;
                continue;
            }
            if (fingerprint.isEmpty()) {
                fingerprint = archive::storage::digest(file.path, copy.original, job);
                if (fingerprint.isEmpty()) {
                    copy.partial = true;
                    break;
                }
            }
            if (!cache.contains(index))
                cache.insert(index, archive::storage::digest(peer.path, peer.original, job));
            const auto digest = cache.value(index);
            if (digest.isEmpty()) {
                copy.partial = true;
                continue;
            }
            if (digest != fingerprint)
                continue;
            if (!archive::storage::identical(file.path, copy.original, peer.path, peer.original, job)) {
                copy.partial = true;
                continue;
            }
            copy.peer = peer.path;
            copy.other = peer.original;
            copy.drives = archive::drive_placement(file.path, peer.path);
            copy.state = copy_status::exact;
            break;
        }
        if (copy.state != copy_status::exact && !copy.partial)
            copy.state = copy_status::not_found;
        copy.checked = QDateTime::currentDateTimeUtc();
        if (!unchanged_document(file))
            copy = {};
    }
    // A long comparison may outlive one of its first verified files.
    for (qsizetype i = 0; i < result.size(); ++i) {
        auto &copy = result[i];
        if (job.stopped())
            return QVector<copy_evidence>(documents.size());
        if (copy.state != copy_status::unchecked &&
            (archive::storage::inspect_file(documents.at(i).file.path) != copy.original ||
             (copy.state == copy_status::exact && archive::storage::inspect_file(copy.peer) != copy.other)))
            copy = {};
    }
    return archive::available(reference) && !job.stopped() ? result : QVector<copy_evidence>(documents.size());
}

bool document_review::current_copy(const reviewed_document &document, const archive::folder &reference) {
    return document.copy.state == copy_status::exact && archive::available(reference) &&
           !inside(normalized_path(document.file.path), reference.path) &&
           inside(normalized_path(document.copy.peer), reference.path) &&
           document.copy.original.identity != document.copy.other.identity && unchanged_document(document.file) &&
           archive::storage::inspect_file(document.file.path) == document.copy.original &&
           archive::storage::inspect_file(document.copy.peer) == document.copy.other;
}
