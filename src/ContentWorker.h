#ifndef FORADECK_CONTENT_WORKER_H
#define FORADECK_CONTENT_WORKER_H

#include <functional>
#include <memory>
#include <QString>
#include <QVector>
class QImage;
class QFile;

// Each worker belongs to a single background queue. Load only the encoder that queue uses.
class ContentWorker {
    struct implementation;
    std::unique_ptr<implementation> data;

public:
    static constexpr int dimensions = 768;
    explicit ContentWorker(const QString &directory);
    ~ContentWorker();
    static bool available();
    static bool runtime_ready();
    static bool supports_image(const QString &format);
    static QImage read_image(const QString &path, int maximum_side = 0);
    static QImage read_image(const QString &path, int maximum_side, const std::function<bool()> &cancelled);
    static QImage read_image(QFile &file, int maximum_side = 0);
    static QImage read_image(QFile &file, int maximum_side, const std::function<bool()> &cancelled);
    static QVector<float> pixels(const QString &path);
    QVector<float> image(const QString &path);
    QVector<float> frame(const QImage &image);
    QVector<float> text(const QString &phrase);

private:
    QVector<float> encode_image(QVector<float> values);
};
#endif
