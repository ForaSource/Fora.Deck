#ifndef FORADECK_CONTENT_MODELS_H
#define FORADECK_CONTENT_MODELS_H

#include <functional>
#include <memory>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QUrl>
#include <QVector>
#include <utility>

class QNetworkAccessManager;
class QNetworkReply;

enum class model_task { visuals, speech, text, speakers };

namespace model_catalog {
struct artifact {
    QString name;
    QString path;
    qint64 bytes;
    QByteArray sha256;
    QString format;
};
// Only comparable, measured runs supplied with the catalog may drive recommendations.
// Speech throughput is seconds of audio per second. Quality is a higher-is-better fraction.
struct measurement {
    QString workload;
    QString processor;
    int threads = 0;
    QString metric;
    double throughput = -1;
    double quality = -1;
    qint64 peak_ram = -1;
    qint64 peak_vram = -1;
};
struct pack {
    model_task task;
    QString id;
    QString name;
    QString source;
    QString revision;
    QString license;
    QString precision;
    QVector<artifact> files;
    qint64 memory_bytes = 0;
    QString languages{};
    QString note{};
    measurement observed{};
    qint64 bytes() const;
};
struct machine {
    QString processor;
    QString architecture;
    QStringList instructions;
    int cores = -1;
    int threads = -1;
    qint64 free_ram = -1;
    qint64 total_ram = -1;
    qint64 free_disk = -1;
    QString adapter;
    qint64 free_vram = -1;
    bool onnx = false;
    bool whisper = false;
    bool video = false;
};
struct assessment {
    bool compatible = false;
    bool recommended = false;
    QString explanation;
    qint64 disk_required = 0;
};
inline constexpr auto legacy_vision = "siglip2-224-dedd1e35";
QVector<pack> packages();
machine inspect(const QString &profile);
assessment assess(const pack &model, const machine &hardware, bool installed = false);
QHash<QString, assessment> compare(const QVector<pack> &catalog, model_task task, const machine &hardware,
                                   const QSet<QString> &installed);
bool allowed_url(const QUrl &url);
bool valid_range(const QByteArray &range, qint64 start, qint64 end, qint64 total);
}

class ContentModels : public QObject {
    Q_OBJECT
    friend class ContentSearchTest;
    struct transfer;
    struct selection;
    std::shared_ptr<transfer> active;
    std::unique_ptr<selection> choices;
    QNetworkAccessManager *network = nullptr;
    QString profile;
    QString folder;
    QString failure;
    QSet<QString> invalid;
    QVector<model_catalog::pack> entries;
    std::function<bool(const model_catalog::pack &, const QString &)> check_engine;
    std::function<model_catalog::machine(const QString &)> inspect_machine = model_catalog::inspect;
    std::function<void(std::function<void()>)> quiesce;
    bool retiring = false;
    QString root;
    void release(std::function<void()> continuation);
    bool erase(const model_catalog::pack &model, const QString &path);
    void next_file();
    void fetch();
    void finish(const QString &error);
    void activate();
    void verify_package();
    QString package_folder(const QString &id) const;
    bool publish(const selection &next);
    void begin(const QString &id, bool download);

public:
    explicit ContentModels(const QString &profile, QObject *parent = nullptr);
    ~ContentModels() override;
    const QString &directory() const { return folder; }
    static qint64 download_bytes();
    static QString library_path(const QString &name);
    static bool verify(const QString &path);
    bool installed() const;
    bool has_files() const;
    bool downloading() const;
    qint64 received() const;
    qint64 transferred() const;
    static bool verify_speech(const QString &id, const QString &path, const std::function<bool()> &cancelled);
    const QString &error() const { return failure; }
    void install();
    void report_invalid(model_task task = model_task::visuals);
    void cancel();
    void remove();

    const QVector<model_catalog::pack> &catalog() const { return entries; }
    const model_catalog::pack *find(const QString &id) const;
    const QString &profile_directory() const { return profile; }
    QString selected(model_task task) const;
    QString active_directory(model_task task) const;
    QString speech_model() const;
    QString external_speech() const;
    bool installed(const QString &id) const;
    qint64 stored_bytes(const QString &id) const;
    QString transfer_id() const;
    qint64 transfer_size() const;
    QString status() const;
    bool busy() const { return active != nullptr || retiring; }
    bool releasing() const { return retiring; }
    void download(const QString &id);
    void use(const QString &id);
    void remove_pack(const QString &id);
    void attach_speech(const QString &path);
    void detach_speech();
    void set_release_handler(std::function<void(std::function<void()>)> handler) { quiesce = std::move(handler); }

signals:
    void progress();
    void changed();
};
#endif
