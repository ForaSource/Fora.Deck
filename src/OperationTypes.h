#ifndef FORADECK_OPERATION_TYPES_H
#define FORADECK_OPERATION_TYPES_H

#include <exception>
#include <memory>
#include <QCoreApplication>
#include <QMetaType>
#include <QString>

#include "CatalogTypes.h"

enum class operation_state { loading, ready, error, cancelled, completed };

enum class operation_error_source { none, validation, sqlite, filesystem, platform, library, internal, updates };

inline QString operation_source_name(const operation_error_source source) {
    switch (source) {
    case operation_error_source::none:
        return "none";
    case operation_error_source::validation:
        return "validation";
    case operation_error_source::sqlite:
        return "SQLite";
    case operation_error_source::filesystem:
        return "filesystem";
    case operation_error_source::platform:
        return "platform";
    case operation_error_source::library:
        return "library";
    case operation_error_source::internal:
        return "internal";
    case operation_error_source::updates:
        return "updates";
    }
    return "unknown";
}

struct operation_error {
    QString user_message;
    QString technical_reason;
    operation_error_source source = operation_error_source::none;
};

enum class launch_origin { manual, scenario, workspace };

struct one_shot_launch {
    app_record expected;
    std::optional<QStringList> arguments;
    std::shared_ptr<std::atomic_bool> allowed;
};

struct launch_context {
    launch_origin origin = launch_origin::manual;
    quint64 generation = 0;
    qint64 configuration_id = 0;
};

Q_DECLARE_METATYPE(launch_context)

struct operation_result {
    quint64 id = 0;
    QString operation;
    operation_state state = operation_state::ready;
    operation_error error;
};

Q_DECLARE_METATYPE(operation_state)
Q_DECLARE_METATYPE(operation_error_source)
Q_DECLARE_METATYPE(operation_error)
Q_DECLARE_METATYPE(operation_result)

inline operation_error exception_error(const QString &operation, const std::exception &error,
                                       const operation_error_source source) {
    const auto reason = QString::fromUtf8(error.what());
    QString message;
    if (source == operation_error_source::validation || source == operation_error_source::platform)
        message = reason;
    else if (operation == "library")
        message = QCoreApplication::translate("Fora.Deck", "Could not open the library: %1").arg(reason);
    else if (operation == "application")
        message = QCoreApplication::translate("Fora.Deck", "Could not save the application.");
    else if (operation == "tag")
        message = QCoreApplication::translate("Fora.Deck", "Could not save the tag.");
    else if (operation == "scenario")
        message = QCoreApplication::translate("Fora.Deck", "Could not save the scenario.");
    else
        message = QCoreApplication::translate("Fora.Deck", "The operation could not be completed: %1").arg(reason);
    return {message, reason, source};
}

inline QString discovery_summary(const qsizetype added, const QVector<discovery_issue> &issues, const QString &status) {
    qsizetype duplicates = 0;
    qsizetype skipped = 0;
    qsizetype errors = 0;
    for (const auto &issue : issues) {
        switch (issue.kind) {
        case discovery_issue_kind::duplicate:
            ++duplicates;
            break;
        case discovery_issue_kind::skipped:
        case discovery_issue_kind::missing_target:
            ++skipped;
            break;
        case discovery_issue_kind::error:
            ++errors;
            break;
        }
    }
    return QCoreApplication::translate("Fora.Deck", "%1 Added: %2. Duplicates: %3. Skipped: %4. Errors: %5.")
        .arg(status)
        .arg(added)
        .arg(duplicates)
        .arg(skipped)
        .arg(errors);
}

inline QString discovery_details(const QString &summary, const QVector<discovery_issue> &issues) {
    QStringList details{summary};
    for (const auto &issue : issues) {
        const auto kind =
            issue.kind == discovery_issue_kind::duplicate ? QCoreApplication::translate("Fora.Deck", "Duplicate")
            : issue.kind == discovery_issue_kind::error   ? QCoreApplication::translate("Fora.Deck", "Error")
                                                          : QCoreApplication::translate("Fora.Deck", "Skipped");
        details.append(QString("[%1] %2: %3").arg(kind, issue.source, issue.reason));
    }
    return details.join('\n');
}

#endif
