#ifndef FORADECK_FILE_QUERY_H
#define FORADECK_FILE_QUERY_H

#include <memory>
#include <optional>
#include <QSet>

#include "SearchQuery.h"

struct file_match;

namespace search_query {
enum class file_field {
    tag,
    extension,
    size,
    path,
    video,
    picture,
    audio,
    document,
    archive,
    empty,
    duplicate,
    period,
    created,
    exclusion
};
enum class type_context { visual, dated, request };
std::optional<file_field> file_type_word(const QString &word, type_context context);

struct query_span {
    qsizetype start = 0;
    qsizetype length = 0;
    qsizetype end() const { return start + length; }
    QString text(const QString &source) const { return source.mid(start, length); }
};

struct file_condition {
    file_field field = file_field::tag;
    query_span span;
    QString value;
    QSet<QString> extensions;
    qint64 minimum = 0;
    qint64 maximum = 0;
    file_period period;
    bool negated = false;
    bool inferred = false;
    std::optional<QRegularExpression> pattern;
    std::optional<SearchQuery> exclusion;

    // An unknown value fails both the positive and the negative test.
    bool accepts(const file_match &match, std::optional<bool> duplicate = {}) const;
};

struct file_clause {
    QString text;
    QVector<file_condition> conditions;
    bool original_syntax = false;
    bool has_type() const;
    bool accepts(const file_match &match, std::optional<bool> duplicate = {}) const;
    bool uses(file_field field) const;
};

struct expression_tree;
struct file_expression {
    QVector<file_clause> branches;
    QVector<file_condition> filters;
    QString error;
    qsizetype error_position = 0;
    std::shared_ptr<const expression_tree> tree;

    bool valid() const { return error.isEmpty(); }
    bool complex() const;
    bool conflicting() const;
    bool describes(file_field type) const;
    bool uses(file_field field) const;
    QString without_filter(qsizetype position) const;
    QString without_filters() const;
    QString with_filter(const QString &filter) const;
    QString diagnostic() const;
};
QString rewrite_file_tag(const QString &text, const QString &old_name, const QString &new_name);

file_expression parse_file_expression(const QString &text, const QDateTime &now = QDateTime::currentDateTime(),
                                      bool expressions = true);
const QSet<QString> &document_extensions();

struct filter_hint {
    query_span span;
    QString value;
    QString description;
};
filter_hint suggest_file_filter(const QString &text, qsizetype cursor);
}
#endif
