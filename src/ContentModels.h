#ifndef FORADECK_CONTENT_MODELS_H
#define FORADECK_CONTENT_MODELS_H

#include <memory>
#include <QObject>

class QNetworkAccessManager;
class QNetworkReply;

class ContentModels : public QObject {
    Q_OBJECT
    struct transfer;
    std::unique_ptr<transfer> active;
    QNetworkAccessManager *network = nullptr;
    QString folder;
    QString failure;
    bool invalid = false;
    void next_file();
    void fetch();
    void finish(const QString &error);

public:
    explicit ContentModels(const QString &profile, QObject *parent = nullptr);
    ~ContentModels() override;
    const QString &directory() const { return folder; }
    static qint64 download_bytes();
    static QString library_path(const QString &name);
    static bool verify(const QString &path);
    bool installed() const;
    bool has_files() const;
    bool downloading() const { return active != nullptr; }
    qint64 received() const;
    const QString &error() const { return failure; }
    void install();
    void report_invalid();
    void cancel();
    void remove();
signals:
    void progress();
    void changed();
};
#endif
