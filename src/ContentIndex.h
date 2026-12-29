#ifndef FORADECK_CONTENT_INDEX_H
#define FORADECK_CONTENT_INDEX_H

#include <functional>
#include <QHash>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVector>

struct content_scope;
struct file_match;
namespace content_documents {
struct pdf_match;
}
namespace content_speech {
struct segment;
}

struct content_features {
    bool photos = true;
    bool video = true;
    bool documents = true;
    bool ocr = false;
    QString speech_model{};
    qint64 quota_bytes = 4LL * 1024 * 1024 * 1024;
    // A profile may enable speech before a local model has been selected.
    bool managed_speech = false;
    bool operator==(const content_features &) const = default;
};

struct image_sample {
    QString path{};
    qint64 size = -1;
    qint64 modified = 0;
    bool external = false;
    qint64 revision = 0;
    bool operator==(const image_sample &) const = default;
};

struct content_progress {
    qint64 ready = 0;
    qint64 skipped = 0;
    qint64 total = 0;
    qint64 reused = 0;
    bool quota_reached = false;
};

// A rebuildable cache. The ordinary file index remains authoritative for every read.
namespace content_index {
using cancellation = std::function<bool()>;
struct frame {
    qint64 milliseconds = -1;
    QVector<float> vector;
};
using encoder = std::function<QVector<frame>(const QString &)>;
using video_encoder = std::function<QVector<frame>(const QString &, QVector<frame> &)>;
bool supported(const QString &path);
using progress_callback = std::function<void(const content_progress &)>;
bool exists(const QString &database);
bool has_files(const QString &database);
bool has_visuals(const QString &database);
qint64 bytes_used(const QString &database);
QVector<float> sample_vector(const content_scope &area, const image_sample &sample);
bool clear(const QString &database);
QString document_text(const content_scope &area, const file_match &match, int max_characters = 12000);
QHash<QString, QString> image_stamp_text(const content_scope &area, const QStringList &paths,
                                         const cancellation &cancelled);
QVector<content_documents::pdf_match> pdf_matches(const content_scope &area, const file_match &match,
                                                  const cancellation &cancelled);
content_progress refresh(const content_scope &area, const encoder &encode, const cancellation &cancelled,
                         const progress_callback &progress, const video_encoder &encode_video = {},
                         const QStringList &watched_roots = {});
namespace detail {
struct cache_access {
    std::function<qint64(const QString &)> file_size; // Negative if absent.
    std::function<bool(const QString &)> remove;
    bool has_files(const QString &database) const;
    qint64 bytes_used(const QString &database) const;
    bool clear(const QString &database) const;
};
using transcriber =
    std::function<bool(const QString &, const QString &, const cancellation &, QVector<content_speech::segment> &)>;
content_progress refresh_with_speech(const content_scope &area, const encoder &encode, const cancellation &cancelled,
                                     const progress_callback &progress, const video_encoder &encode_video,
                                     const QStringList &watched_roots, const transcriber &transcribe);
}
// A caller can refine FTS candidates and inspect the same authorized text that produced the quote.
struct text_filter {
    QRegularExpression literal;
    std::function<void(const file_match &, QStringView)> inspect;
    bool incomplete = false;
};
QVector<file_match> find(const content_scope &area, const QVector<float> &query, float threshold, int limit,
                         const std::function<bool(file_match &)> &filter, const cancellation &cancelled,
                         const QString &phrase = {}, text_filter *check = nullptr);
}
#endif
