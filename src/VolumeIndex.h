#ifndef FORADECK_VOLUME_INDEX_H
#define FORADECK_VOLUME_INDEX_H

#include <functional>
#include <optional>
#include <QByteArray>
#include <QMap>
#include <QSet>
#include <QStringList>
#include <QVector>

#include "ServiceProtocol.h"

namespace volume_index {
using cancellation = std::function<bool()>;
using purpose = service_protocol::purpose;
struct directory;

struct request {
    QString root;
    purpose selection = purpose::space;
    int depth = -1;
    QStringList exclusions;
    // Transport correlation only. Use a new value when replacing a subscription.
    quint64 generation = 0;
    cancellation cancelled;
    int packet_size = service_protocol::frame_limit;
    // Stable profile and policy identity. Independent of transient request generations.
    QByteArray binding{};
    // Transient progress only. The first new file is relative to this directory's accumulated listing.
    std::function<void(const directory &, qsizetype)> listed{};
    std::function<void()> connected{};
    // The service asked for a local scan before sending even the root listing.
    std::function<void()> on_retry{};
    // A one-time space measurement has no USN dependency or resumable position.
    bool quick_measure = false;
};

struct file {
    QString name;
    quint64 object = 0;
    quint32 attributes = 0;
    qint64 size = -1;
    qint64 created = 0;
    qint64 modified = 0;
    qint64 revision = 0;
    // For space requests, use inspect_space if these fields cannot be verified on NTFS.
    qint64 allocated = -1;
    qint64 links = 0;
    qint64 write_time = 0;
    QByteArray identity{};
};

struct directory {
    QString path;
    quint64 object = 0;
    quint64 parent = 0;
    quint32 attributes = 0;
    qint64 created = 0;
    qint64 modified = 0;
    bool empty = true;
    quint32 skipped = 0;
    QVector<file> files;
    QStringList children;
    QByteArray identity{};
    qint64 allocated = -1;
};

struct delta {
    QStringList folders;
    QSet<QString> recursive;
    QByteArray cursor;
    quint64 listing_ms = 0;
    quint64 access_ms = 0;
    quint64 refinement_ms = 0;
};

struct snapshot {
    QMap<QString, directory> directories;
    // Changes up to completion.cursor are already folded into the returned directories.
    delta completion;
    bool one_shot = false;
    bool local = false;
};

// A cursor is a position, never a grant. Consumers persist it only with their corresponding data.
std::optional<snapshot> enumerate(const request &scope);
std::optional<snapshot> measure_locally(const request &scope);
std::optional<delta> changes(const request &scope, const QByteArray &cursor);
std::optional<delta> changes(const QString &root, const QByteArray &cursor, const cancellation &cancelled = {});

// Serialize full scans of overlapping roots across the independent survey and index workers.
class ScanGuard {
    QStringList owned;

public:
    ScanGuard(const QStringList &roots, const cancellation &cancelled);
    ScanGuard(const ScanGuard &) = delete;
    ScanGuard &operator=(const ScanGuard &) = delete;
    ~ScanGuard();
    explicit operator bool() const { return !owned.isEmpty(); }
};

namespace detail {
using exchange =
    std::function<bool(const service_protocol::bytes &, const std::function<bool(const service_protocol::bytes &)> &)>;
std::optional<snapshot> receive(const request &scope, const QByteArray &position, const exchange &transport);
}
}
#endif
