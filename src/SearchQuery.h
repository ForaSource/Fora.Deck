#ifndef FORADECK_SEARCH_QUERY_H
#define FORADECK_SEARCH_QUERY_H

#include <optional>
#include <QDateTime>
#include <QRegularExpression>
#include <QStringList>
#include <QVector>

class SearchQuery {
public:
    struct SearchField {
        QString text;
        QStringList words;
        QString initials;
    };
    struct SearchableData {
        QVector<SearchField> names;
        SearchField file_name;
        QStringList tags;
    };

private:
    struct search_term {
        QString literal;
        QString alternate;
        int maximum_distance = 0;
    };
    QVector<search_term> terms;
    QStringList required_tags;
    QStringList excluded_tags;
    QString phrase;
    QString alternate_phrase;
    bool incomplete_tag = false;
    bool abbreviations_enabled = false;

public:
    explicit SearchQuery(const QString &text = {});
    static SearchableData prepare(const QString &name, const QString &file_name, const QStringList &tags,
                                  const QStringList &aliases = {});
    int rank(const SearchableData &data, bool suggestions = true) const;
    int rank(const QString &name, const QString &file_name, const QStringList &tags,
             const QStringList &aliases = {}) const;
    static bool accepts_rank(int rank, int best_rank);
    QString tag_hint(const QStringList &known_tags) const;
    bool has_text() const { return !terms.isEmpty(); }
};

namespace search_query {
struct file_period {
    enum class source { modified, added, opened, created };
    QString terms;
    qint64 from_ms = 0;
    qint64 until_ms = 0;
    source field = source::modified;
    qsizetype start = 0;
    qsizetype length = 0;
    QString label{};
    // A skipped calendar day has equal, nonzero boundaries and must match no files.
    bool active() const { return until_ms > from_ms || (from_ms && until_ms == from_ms); }
    bool set_calendar_range(QDate start, QDate end, const QDateTime &now);
    bool contains(qint64 modified_ms, qint64 added_ms, qint64 opened_s, qint64 created_ms = 0) const;
};
file_period parse_file_period(const QString &text, const QDateTime &now = QDateTime::currentDateTime(),
                              bool natural = true);
std::optional<qint64> file_quantity(const QString &word);
QString without_tags(const QString &text, QStringList *tags = nullptr);
QString rewrite_tag(const QString &text, const QString &old_name, const QString &new_name);
QString switch_layout(const QString &text);
std::optional<QRegularExpression> file_pattern(const QString &text);
bool is_path(const QString &text);
QString expanded_path(const QString &text);
struct calculation {
    bool recognized = false;
    std::optional<double> value;
};
calculation calculate(const QString &text);
}

#endif
