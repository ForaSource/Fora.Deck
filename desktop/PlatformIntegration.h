#ifndef FORADECK_PLATFORM_INTEGRATION_H
#define FORADECK_PLATFORM_INTEGRATION_H

#include <atomic>
#include <functional>
#include <memory>
#include <QAbstractNativeEventFilter>
#include <QImage>
#include <QKeySequence>
#include <QObject>
#include <QSet>

#include "Application.h"
#include "CatalogTypes.h"

class QWidget;
class QFile;
class QUrl;
class QIcon;
#ifdef Q_OS_LINUX
class LinuxHotkeyState;
#endif

namespace desktop_platform {
QString default_global_shortcut();
QString default_overlay_shortcut();
void activate_overlay(QWidget *window);
using launch_mode = Application::launch_mode;
bool window_activation_supported();
qint64 launch_application(const app_record &record, launch_mode mode);

void open_folder(const QString &path);
// Run on a worker. Fall back to opening the parent directory if selection isn't supported.
bool reveal_file(const QString &path);
bool open_url(const QUrl &url);
bool installed_for_updates();
bool start_update_installer(const QString &path, QString &error);
QImage application_icon(const QString &path);
#ifdef Q_OS_WIN
QByteArray update_installer_identity(QFile &installer);
bool remove_update_installer(const QString &path, const QByteArray &identity, const QByteArray &digest);
void update_shortcut_icon(const QIcon &icon);
#endif
struct file_association {
    QString name;
    QImage icon;
    QString icon_name;
};
// Resolve associations on a worker; convert icon_name through QIcon on the GUI thread.
file_association default_file_application(const QString &path);

bool set_autostart(bool enabled, QString &error);
bool animations_enabled();
#ifdef Q_OS_WIN
bool idle_for_indexing();
#endif
bool translucent_windows_supported();
#ifdef Q_OS_WIN
QImage search_backdrop(QWidget *window, const QRect &area);
#else
// The panel bounds and corner radius are in window-local logical pixels. Paint an opaque panel on failure.
bool set_search_blur(QWidget *window, const QRect &area, int radius, bool enabled);
#endif
void apply_backdrop(QWidget *window, bool dark, bool glass);
}

class GlobalHotkey : public QObject, public QAbstractNativeEventFilter {
    Q_OBJECT
private:
    QKeySequence sequence;
    QKeySequence refused_sequence;
#ifdef Q_OS_LINUX
    const QString action_key;
    std::unique_ptr<LinuxHotkeyState> linux_state;
#else
    int current_id = 0;
    inline static int next_id = 1;
#endif

public:
    explicit GlobalHotkey(QString key, QObject *parent = nullptr);
    ~GlobalHotkey() override;
    bool set_sequence(const QKeySequence &value, QString &error);
    // Applying a theme must not repeat a shortcut request the user has already refused.
    bool refresh_sequence(const QKeySequence &value, QString &error) {
        return (!value.isEmpty() && value == refused_sequence) || set_sequence(value, error);
    }
    bool nativeEventFilter(const QByteArray &event_type, void *message, qintptr *result) override;

signals:
    void activated();
    void registration_failed(const QString &message);
};

#endif
