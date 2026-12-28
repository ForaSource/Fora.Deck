#ifndef FORADECK_DOCUMENT_REVIEW_H
#define FORADECK_DOCUMENT_REVIEW_H

#include <optional>
#include <QStringList>
#include <QVector>

#include "Archive.h"
#include "FileManager.h"

namespace document_review {
constexpr int max_requests = 40;
constexpr int max_hits = 100;
enum class kind { other, invoice, contract, acceptance, report, order };
enum class status { missing, options, found };
enum class edition { unknown, draft, corrected, final, signed_document };
enum class relationship { unrelated, possible, related, revision };

struct period {
    int year = 0;
    QString evidence;
    bool from_name = false;
    bool conflict = false;
    bool corrected = false;
};

struct reference {
    kind type;
    QString number;
    QString evidence;
    bool primary;
};

struct description {
    kind type = kind::other;
    QString party;
    QStringList party_identities;
    QStringList tax_numbers;
    QDate issued;
    QString title;
    QVector<reference> references;
    period reporting;
    edition version = edition::unknown;
    bool sensitive = false;
    QString group_name;
};

period reporting_period(const QString &name, const QString &text);
description describe(const QString &name, const QString &text);
relationship relate(const description &first, const description &second, QString *common_reference = nullptr,
                    QString *evidence = nullptr);
QString correction_key(const file_match &file);

enum class copy_status { unchecked, not_found, exact };
struct copy_evidence {
    copy_status state = copy_status::unchecked;
    QString peer;
    archive::revision original;
    archive::revision other;
    archive::placement drives = archive::placement::unknown;
    QDateTime checked;
    bool partial = false;
};
struct reviewed_document {
    file_match file;
    description info;
    QStringList workspaces;
    bool indexed = false;
    bool protected_location = false;
    bool in_downloads = false;
    copy_evidence copy;
    bool review_extra_copy(int current_year) const;
};

// Read only already authorized, current index records. Comparing files is a separate, explicit operation.
QVector<reviewed_document> inspect(const QVector<file_match> &files, const content_scope &area,
                                   const QVector<workspace_record> &workspaces, const QStringList &protected_folders,
                                   const QString &downloads, const archive::control &job = {});
QVector<copy_evidence> check_copies(const QVector<reviewed_document> &documents, const archive::folder &reference,
                                    const archive::control &job = {});
bool current_copy(const reviewed_document &document, const archive::folder &reference);

struct request {
    QString text;
    QString key;
    QString party;
    kind type = kind::other;
    bool file_name = false;
    bool uncertain = false;
    bool by_order = false;
    QString party_role;
    QString party_form;
};

struct candidate {
    file_match file;
    bool exact = false;
    bool name_match = false;
};

struct result {
    request item;
    QVector<candidate> choices;
    bool limited = false;
    status state() const;
};

QStringList split_list(const QString &text);
request parse(const QString &text);
kind document_kind(const QString &text);
QString counterparty(const QString &text);
bool has_reference(const QString &text, const QString &number);
bool partial_index(const FileManager &files, bool include_text = true);
QString name_query(const QString &number);
struct indexed_matches {
    QVector<file_match> files;
    QHash<QString, QString> beginnings;
    bool limited = false;
};
void search_reference(const FileManager &files, const QString &key, QObject *receiver,
                      const std::shared_ptr<std::atomic<quint64>> &revision, bool checklist, int limit,
                      std::function<void(indexed_matches)> completed);
result evaluate(const request &item, const QVector<file_match> &names, const QVector<file_match> &contents,
                bool limited = false, const QHash<QString, QString> &beginnings = {});
}
#endif
