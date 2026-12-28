#ifndef FORADECK_ATTACHMENTS_H
#define FORADECK_ATTACHMENTS_H

#include <functional>
#include <memory>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QVector>

#include "AttachmentExport.h"

class DesktopService;
class QDialog;
class QFutureWatcherBase;
class QImage;
class QMimeData;
class QWidget;

class AttachmentSet final : public QObject {
    Q_OBJECT
    friend class AttachmentsTest;
    using item = attachment_export::selection;
    class TemporaryImages;
    DesktopService &service;
    QVector<item> items;
    std::unique_ptr<TemporaryImages> temporary;
    QPointer<QDialog> dialog;
    quint64 generation = 0;
    QFutureWatcherBase *add_files(const QStringList &paths, std::function<item(const QString &)> inspect);
    QStringList checked_paths() const;

public:
    explicit AttachmentSet(DesktopService &service);
    ~AttachmentSet() override;
    bool add(const QString &path);
    bool paste_image(const QImage &image);
    void show(QWidget *parent);
    qsizetype size() const { return items.size(); }
    QStringList paths() const {
        QStringList result;
        result.reserve(items.size());
        for (const auto &entry : items)
            result.append(entry.path);
        return result;
    }
    void remove(qsizetype index);
    void clear();
    QMimeData *file_data() const;

signals:
    void changed();
    void problem(const QString &description) const;
};
#endif
