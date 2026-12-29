#include <QtGlobal>

#include "installation_manager.h"

#ifdef Q_OS_WIN
#include <QDesktopServices>
#include <QUrl>
#else
#include <exception>
#include <QProcess>
#include <QStandardPaths>

#include "Application.h"

namespace {
struct command {
    QString executable;
    QStringList arguments;
};

command installed_applications() {
    // Do not execute a catalog entry, an uninstall string or an arbitrary
    // helper found on the working directory's PATH.
    const QStringList directories{"/usr/bin", "/usr/local/bin", "/bin", "/snap/bin"};
    const command gnome{"gnome-software", {"--mode=installed"}};
    const command kde{"plasma-discover", {"--mode", "Installed"}};
    const bool plasma = qEnvironmentVariable("XDG_CURRENT_DESKTOP").contains("KDE", Qt::CaseInsensitive);
    const command choices[] = {
        plasma ? kde : gnome, plasma ? gnome : kde, {"pamac-manager", {}}, {"mintinstall", {}}, {"snap-store", {}}};
    for (const auto &candidate : choices) {
        const auto location = QStandardPaths::findExecutable(candidate.executable, directories);
        if (!location.isEmpty())
            return {location, candidate.arguments};
    }
    return {};
}
}
#endif

bool installation_manager::available() {
#ifdef Q_OS_WIN
    return true;
#else
    return !installed_applications().executable.isEmpty();
#endif
}

bool installation_manager::open() {
#ifdef Q_OS_WIN
    return QDesktopServices::openUrl(QUrl("ms-settings:appsfeatures"));
#else
    const auto manager = installed_applications();
    if (manager.executable.isEmpty())
        return false;
    QProcess process;
    try {
        process.setProcessEnvironment(Application::environment());
    } catch (const std::exception &) {
        return false;
    }
    process.setProgram(manager.executable);
    process.setArguments(manager.arguments);
    return process.startDetached();
#endif
}
