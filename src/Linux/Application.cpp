#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <memory>
#include <QScopeGuard>
#include <stdexcept>
#include <time.h>
#include <utility>

#include "Application.h"
#include "LaunchArguments.h"
#include "LinuxProcessor.h"
#include "PathHelpers.h"
#include "ProcessIdentity.h"

std::uint32_t Application::get_pid() const noexcept {
    if (!this->process_handle) {
        return 0;
    }
    try {
        std::error_code error;
        const auto identity = std::static_pointer_cast<foradeck::process_identity>(this->process_handle);
        return foradeck::is_process_alive(*identity, error) ? this->pid : 0;
    } catch (...) {
        return 0;
    }
}

std::string Application::read_application_name(const std::filesystem::path &executable_path) {
    const auto filename_utf8 = executable_path.stem().u8string();
    const std::string fallback_name(filename_utf8.begin(), filename_utf8.end());

    return fallback_name;
}

std::uint32_t Application::launch(const std::wstring &arguments, const std::filesystem::path &working_directory) {
    const std::filesystem::path executable_path = this->get_file_path();
    if (executable_path.empty()) {
        throw std::invalid_argument("Application executable path is empty");
    }

    auto identity = std::make_shared<foradeck::process_identity>();
    *identity = foradeck::launch_process(executable_path, arguments, working_directory);
    this->pid = identity->pid;
    this->process_handle = std::move(identity);
    return this->pid;
}

#include <algorithm>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDirIterator>
#include <QHash>
#include <QLocale>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>

#include "ApplicationPaths.h"
#include "Heartbeat.h"

namespace {
QProcessEnvironment application_environment() {
    auto environment = QProcessEnvironment::systemEnvironment();
    if (!application_paths::bundled_runtime())
        return environment;
    // Only Fora.Deck needs bundled Qt; child applications use the original environment.
    for (const auto &name :
         {QString("LD_LIBRARY_PATH"), QString("QT_PLUGIN_PATH"), QString("QT_QPA_PLATFORM_PLUGIN_PATH")}) {
        const auto original = "FORADECK_ORIGINAL_" + name;
        if (environment.value(original + "_SET") == "x")
            environment.insert(name, environment.value(original));
        else
            environment.remove(name);
    }
    for (const auto &name : environment.keys()) {
        if (name.startsWith("FORADECK_"))
            environment.remove(name);
    }
    for (const auto &name : {"APPDIR", "APPIMAGE", "OWD", "ARGV0"})
        environment.remove(name);
    return environment;
}

struct desktop_entry {
    QString path;
    QHash<QString, QString> values;

    bool flag(const QString &key) const { return values.value(key) == "true"; }
};

QString absolute_path(const QString &path) {
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

QString canonical_path(const QString &path) {
    const QFileInfo info(path);
    const auto canonical = info.canonicalFilePath();
    return canonical.isEmpty() ? absolute_path(path) : canonical;
}

QString xdg_home(const char *const variable, const QString &fallback) {
    const auto value = qEnvironmentVariable(variable);
    return QFileInfo(value).isAbsolute() ? QDir::cleanPath(value) : QDir::homePath() + fallback;
}

QStringList application_directories() {
    QStringList result{xdg_home("XDG_DATA_HOME", "/.local/share") + "/applications"};
    auto directories = qEnvironmentVariable("XDG_DATA_DIRS");
    if (directories.isEmpty())
        directories = "/usr/local/share:/usr/share";
    for (const auto &directory : directories.split(':', Qt::SkipEmptyParts)) {
        if (QFileInfo(directory).isAbsolute())
            result.append(QDir::cleanPath(directory) + "/applications");
    }
    result.removeDuplicates();
    return result;
}

QString unescape_value(const QString &value) {
    QString result;
    result.reserve(value.size());
    for (qsizetype index = 0; index < value.size(); ++index) {
        const auto character = value[index];
        if (character != '\\' || index + 1 == value.size()) {
            result += character;
            continue;
        }
        const auto escaped = value[++index];
        if (escaped == 's')
            result += ' ';
        else if (escaped == 'n')
            result += '\n';
        else if (escaped == 't')
            result += '\t';
        else if (escaped == 'r')
            result += '\r';
        else if (escaped == '\\' || escaped == ';')
            result += escaped;
        else {
            // Exec has a second escaping layer that is parsed separately.
            result += '\\';
            result += escaped;
        }
    }
    return result;
}

QByteArray desktop_contents(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error(QCoreApplication::translate("Fora.Deck", "Could not read %1: %2")
                                     .arg(path, file.errorString())
                                     .toStdString());
    constexpr auto limit = 4 * 1024 * 1024;
    const auto bytes = file.read(limit + 1);
    if (file.error() != QFileDevice::NoError)
        throw std::runtime_error(file.errorString().toStdString());
    if (bytes.size() > limit)
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "The .desktop file is too large.").toStdString());
    return bytes;
}

desktop_entry read_entry(const QString &path, const QByteArray &approved_digest = {}, QByteArray *digest = nullptr) {
    // Validate the same snapshot that supplies Exec, Path and Terminal.
    const auto bytes = desktop_contents(path);
    if (digest)
        *digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    if (!approved_digest.isEmpty() && QCryptographicHash::hash(bytes, QCryptographicHash::Sha256) != approved_digest)
        throw std::runtime_error(
            QCoreApplication::translate("Workspaces", "Application configuration changed. Run preflight again.")
                .toStdString());
    desktop_entry entry{absolute_path(path), {}};
    bool in_entry = false;
    const auto lines = QString::fromUtf8(bytes).split('\n');
    for (auto line : lines) {
        if (line.endsWith('\r'))
            line.chop(1);
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith('#'))
            continue;
        if (line.startsWith('[')) {
            in_entry = line == "[Desktop Entry]";
            continue;
        }
        if (!in_entry)
            continue;
        const auto separator = line.indexOf('=');
        if (separator > 0)
            entry.values.insert(line.left(separator).trimmed(), unescape_value(line.mid(separator + 1).trimmed()));
    }
    return entry;
}

QString localized_value(const desktop_entry &entry, const QString &key) {
    auto locale = qEnvironmentVariable("LC_ALL");
    if (locale.isEmpty())
        locale = qEnvironmentVariable("LC_MESSAGES");
    if (locale.isEmpty())
        locale = qEnvironmentVariable("LANG");
    if (locale.isEmpty())
        locale = QLocale::system().name();
    const auto modifier_index = locale.indexOf('@');
    const auto modifier = modifier_index >= 0 ? locale.mid(modifier_index) : QString{};
    if (modifier_index >= 0)
        locale.truncate(modifier_index);
    const auto encoding_index = locale.indexOf('.');
    if (encoding_index >= 0)
        locale.truncate(encoding_index);
    const auto language = locale.section('_', 0, 0);
    const QStringList candidates{locale + modifier, locale, language + modifier, language};
    for (const auto &candidate : candidates) {
        const auto localized_key = key + '[' + candidate + ']';
        if (entry.values.contains(localized_key))
            return entry.values.value(localized_key);
    }
    return entry.values.value(key);
}

QString executable_path(const QString &program) {
    if (program.isEmpty() || program.contains(QChar::Null))
        return {};
    if (!QFileInfo(program).isAbsolute()) {
        if (program.contains('/'))
            return {};
        return QStandardPaths::findExecutable(program);
    }
    const QFileInfo info(program);
    return info.isFile() && info.isExecutable() ? info.absoluteFilePath() : QString{};
}

bool visible_entry(const desktop_entry &entry) {
    if (entry.values.value("Type") != "Application" || entry.flag("Hidden") || entry.flag("NoDisplay"))
        return false;
    const auto desktops = qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(':', Qt::SkipEmptyParts);
    const auto only_show = entry.values.value("OnlyShowIn").split(';', Qt::SkipEmptyParts);
    const auto not_show = entry.values.value("NotShowIn").split(';', Qt::SkipEmptyParts);
    for (const auto &desktop : desktops) {
        if (only_show.contains(desktop))
            return true;
        if (not_show.contains(desktop))
            return false;
    }
    return !entry.values.contains("OnlyShowIn");
}

// Exec из .desktop имеет собственные правила кавычек и field codes.
QStringList split_command(const QString &command) {
    QStringList result;
    QString current;
    bool quoted = false;
    bool started = false;
    for (qsizetype index = 0; index < command.size(); ++index) {
        const auto character = command[index];
        if (character == QChar::Null)
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "The command contains a null character.").toStdString());
        if (character == '"') {
            quoted = !quoted;
            started = true;
        } else if (character == '\\' && index + 1 < command.size()) {
            const auto escaped = command[index + 1];
            if (!quoted || escaped == '"' || escaped == '`' || escaped == '$' || escaped == '\\') {
                current += escaped;
                ++index;
            } else {
                current += character;
            }
            started = true;
        } else if (!quoted && character.isSpace()) {
            if (started) {
                result.append(current);
                current.clear();
                started = false;
            }
        } else {
            current += character;
            started = true;
        }
    }
    if (quoted)
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "The command has an unclosed double quote.").toStdString());
    if (started)
        result.append(current);
    return result;
}

QStringList user_arguments(const QString &arguments) {
    const auto utf8 = arguments.toUtf8();
    const auto parsed =
        foradeck::split_launch_arguments(std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())));
    QStringList result;
    result.reserve(static_cast<qsizetype>(parsed.size()));
    for (const auto &argument : parsed)
        result.append(QString::fromUtf8(argument.data(), static_cast<qsizetype>(argument.size())));
    return result;
}

QStringList entry_command(const desktop_entry &entry) {
    const auto tokens = split_command(entry.values.value("Exec"));
    QStringList result;
    int file_codes = 0;
    for (const auto &token : tokens) {
        if (token == "%i") {
            const auto icon = localized_value(entry, "Icon");
            if (!icon.isEmpty())
                result.append({"--icon", icon});
            continue;
        }
        QString expanded;
        bool removed_code = false;
        for (qsizetype index = 0; index < token.size(); ++index) {
            if (token[index] != '%') {
                expanded += token[index];
                continue;
            }
            if (++index == token.size())
                throw std::invalid_argument(
                    QCoreApplication::translate("Fora.Deck", "Invalid Exec field code in .desktop.").toStdString());
            const auto code = token[index];
            if (QStringView(u"fFuU").contains(code) && ++file_codes > 1)
                throw std::invalid_argument(
                    QCoreApplication::translate("Fora.Deck", "Exec may contain only one file or URL field code.")
                        .toStdString());
            if ((code == 'F' || code == 'U') && token.size() != 2)
                throw std::invalid_argument(
                    QCoreApplication::translate("Fora.Deck", "An Exec file list code must be a separate argument.")
                        .toStdString());
            if (code == '%')
                expanded += '%';
            else if (code == 'c')
                expanded += localized_value(entry, "Name");
            else if (code == 'k')
                expanded += entry.path;
            else if (QStringView(u"fFuUdDnNvm").contains(code))
                removed_code = true;
            else
                throw std::invalid_argument(
                    QCoreApplication::translate("Fora.Deck", "Unsupported Exec field code in .desktop.").toStdString());
        }
        // Fora.Deck launches applications without files, so %f/%F/%u/%U produce no arguments.
        if (!expanded.isEmpty() || !removed_code)
            result.append(expanded);
    }
    if (result.isEmpty() || result.front().isEmpty() || result.front().contains('='))
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "The .desktop file has no valid Exec command.").toStdString());
    return result;
}

QString dbus_service(const desktop_entry &entry) {
    if (!entry.flag("DBusActivatable"))
        return {};
    const auto service = QFileInfo(entry.path).completeBaseName();
    static const QRegularExpression service_name("^[A-Za-z_-][A-Za-z0-9_-]*(?:\\.[A-Za-z_-][A-Za-z0-9_-]*)+$");
    if (!service_name.match(service).hasMatch())
        return {};
    return service;
}

bool can_activate_dbus(const app_record &record) {
    return record.arguments.isEmpty() && record.working_directory.isEmpty() &&
           !Application::requires_fresh_launch(record);
}

void validate_entry_command(const desktop_entry &entry) {
    const auto command = entry_command(entry);
    if (executable_path(command.front()).isEmpty())
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "The executable specified by Exec is unavailable.").toStdString());
}

void validate_entry(const desktop_entry &entry) {
    if (entry.values.value("Type") != "Application" || entry.flag("Hidden"))
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "The .desktop file does not contain an available application.")
                .toStdString());
    if (localized_value(entry, "Name").isEmpty())
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "The .desktop file has no application name.").toStdString());
    const auto try_exec = entry.values.value("TryExec");
    if (!try_exec.isEmpty() && executable_path(try_exec).isEmpty())
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "The TryExec executable is unavailable.").toStdString());
    const auto directory = entry.values.value("Path");
    if (!directory.isEmpty() && !QFileInfo(directory).isAbsolute())
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "The .desktop working directory must be absolute.").toStdString());
    if (entry.flag("DBusActivatable")) {
        if (dbus_service(entry).isEmpty())
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "Invalid D-Bus service name in .desktop.").toStdString());
    } else
        validate_entry_command(entry);
}

void resolve_entry(app_record &result, const desktop_entry &entry) {
    validate_entry(entry);
    result.name = localized_value(entry, "Name");
    // Path belongs to the desktop entry. An explicit override disables D-Bus activation.
    if (!entry.values.value("Exec").isEmpty())
        result.executable_path = executable_path(entry_command(entry).front());
}

bool activate_dbus(const desktop_entry &entry) {
    const auto service = dbus_service(entry);
    if (service.isEmpty())
        return false;
    auto object_path = '/' + service;
    object_path.replace('.', '/');
    object_path.replace('-', '_');
    auto message = QDBusMessage::createMethodCall(service, object_path, "org.freedesktop.Application", "Activate");
    message << QVariantMap{};
    const auto reply = QDBusConnection::sessionBus().call(message, QDBus::Block, 5000);
    return reply.type() != QDBusMessage::ErrorMessage;
}

QStringList terminal_command(const QStringList &command) {
    const auto configured = qEnvironmentVariable("TERMINAL");
    if (!configured.isEmpty()) {
        auto terminal = split_command(configured);
        if (!terminal.isEmpty() && !executable_path(terminal.front()).isEmpty()) {
            terminal.append("-e");
            terminal.append(command);
            return terminal;
        }
    }
    const QList<QPair<QString, QString>> terminals{{"x-terminal-emulator", "-e"}, {"konsole", "-e"},
                                                   {"gnome-terminal", "--"},      {"kgx", "--"},
                                                   {"xfce4-terminal", "-x"},      {"xterm", "-e"}};
    for (const auto &[terminal, separator] : terminals) {
        const auto executable = executable_path(terminal);
        if (!executable.isEmpty()) {
            QStringList result{executable, separator};
            result.append(command);
            return result;
        }
    }
    throw std::runtime_error(
        QCoreApplication::translate("Fora.Deck",
                                    "This application requires a terminal. Install one or set the TERMINAL variable.")
            .toStdString());
}

struct catalog_identity {
    QString executable;
    QStringList arguments;
    QSet<qsizetype> file_arguments;
    QString flatpak_id;
    QString snap_name;
    quint32 dbus_pid = 0;
    bool interpreter = false;
    bool script = false;
    bool script_identified = false;
};

QByteArray read_process_data(const QString &path, const qint64 limit) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.read(limit);
}

bool unwrap_environment(QStringList &command, QString &directory, QString &search_path) {
    if (command.isEmpty())
        return false;
    if (QFileInfo(command.front()).fileName() != "env")
        return true;
    command.removeFirst();
    bool options = true;
    bool directory_changed = false;
    QString env_directory;
    while (!command.isEmpty()) {
        const auto argument = command.front();
        if (options && (argument == "--" || argument == "-")) {
            if (argument == "-")
                search_path.clear();
            options = false;
            command.removeFirst();
        } else if (options && (argument == "-C" || argument == "--chdir")) {
            if (command.size() < 2)
                return false;
            command.removeFirst();
            env_directory = command.takeFirst();
            directory_changed = true;
        } else if (options && (argument.startsWith("--chdir=") || argument.startsWith("-C"))) {
            env_directory = argument.mid(argument.startsWith("--chdir=") ? 8 : 2);
            directory_changed = true;
            command.removeFirst();
        } else if (options && (argument == "-u" || argument == "--unset")) {
            if (command.size() < 2)
                return false;
            command.removeFirst();
            if (command.takeFirst() == "PATH")
                search_path.clear();
        } else if (options && (argument.startsWith("--unset=") || argument.startsWith("-u"))) {
            if (argument == "--unset=PATH" || argument == "-uPATH")
                search_path.clear();
            command.removeFirst();
        } else if (options && (argument == "-i" || argument == "--ignore-environment")) {
            search_path.clear();
            command.removeFirst();
        } else if (options && argument.startsWith('-')) {
            return false;
        } else if (argument.contains('=')) {
            if (argument.startsWith("PATH="))
                search_path = argument.mid(5);
            options = false;
            command.removeFirst();
        } else {
            break;
        }
    }
    if (directory_changed) {
        if (env_directory.isEmpty())
            return false;
        // GNU env applies the final -C once, relative to its launch directory.
        directory = QDir(directory).absoluteFilePath(env_directory);
    }
    return !command.isEmpty();
}

QString wrapped_executable(const QString &program, const QString &directory, const QString &search_path) {
    if (program.isEmpty() || program.contains(QChar::Null))
        return {};
    if (program.contains('/'))
        return executable_path(QDir(directory).absoluteFilePath(program));
    // An unset PATH is implementation-defined for env. Never fall back to Fora.Deck's PATH.
    if (search_path.isNull())
        return {};
    for (const auto &component : search_path.split(':')) {
        const auto root = QDir(directory).absoluteFilePath(component);
        const auto candidate = executable_path(QDir(root).filePath(program));
        if (!candidate.isEmpty())
            return candidate;
    }
    return {};
}

bool shared_interpreter(const QString &program) {
    return program.startsWith("python") || program == "perl" || program == "ruby" || program == "node" ||
           program == "java" || program == "bash" || program == "dash" || program == "zsh" || program == "sh";
}

catalog_identity application_identity(const app_record &record, const foradeck::process_file_reader &read_file) {
    catalog_identity result;
    const auto &path = record.path;
    auto directory = record.working_directory;
    QStringList command{path};
    if (QFileInfo(path).suffix() == "desktop") {
        const auto entry = read_entry(path);
        if (directory.isEmpty())
            directory = entry.values.value("Path");
        const auto service = dbus_service(entry);
        if (!service.isEmpty()) {
            if (auto *interface = QDBusConnection::sessionBus().interface()) {
                const auto pid = interface->servicePid(service);
                if (pid.isValid())
                    result.dbus_pid = pid.value();
            }
        }
        result.flatpak_id = entry.values.value("X-Flatpak");
        result.snap_name = entry.values.value("X-SnapInstanceName");
        if (entry.values.value("Exec").isEmpty())
            return result;
        try {
            command = entry_command(entry);
        } catch (const std::invalid_argument &) {
            if (!service.isEmpty())
                return result;
            throw;
        }
    } else if (directory.isEmpty()) {
        directory = QFileInfo(path).absolutePath();
    }
    command.append(user_arguments(record.arguments));
    auto search_path = qEnvironmentVariable("PATH");
    const bool wrapped = QFileInfo(command.front()).fileName() == "env";
    if (!unwrap_environment(command, directory, search_path))
        return result;
    result.executable =
        wrapped ? wrapped_executable(command.front(), directory, search_path) : executable_path(command.front());
    const auto program = QFileInfo(command.front()).fileName();
    if (!result.executable.isEmpty()) {
        result.executable = canonical_path(result.executable);
        const auto prefix = read_file(result.executable, 4096);
        if (prefix.startsWith("#!")) {
            auto interpreter = foradeck::script_command(prefix);
            if (!unwrap_environment(interpreter, directory, search_path))
                return {};
            result.arguments = interpreter.mid(1);
            result.arguments.append(result.executable);
            result.script = true;
            const auto image = wrapped_executable(interpreter.front(), directory, search_path);
            result.executable = image.isEmpty() ? QString{} : canonical_path(image);
        } else {
            result.arguments = command.mid(1);
        }
        // A shared interpreter can be a symlink to a differently named runtime, or vice versa.
        result.interpreter =
            result.script || shared_interpreter(program) || shared_interpreter(QFileInfo(result.executable).fileName());
    }
    // Resolve expected paths once, in the launch directory. A process may change its cwd later.
    if (result.interpreter) {
        // A later argument may refer to a data file shared by several scripts. It cannot
        // establish the script's identity if the script itself is missing or ambiguous.
        qsizetype script_index = result.script ? result.arguments.size() - 1 : -1;
        for (qsizetype index = 0; index < result.arguments.size(); ++index) {
            auto &argument = result.arguments[index];
            if (argument.startsWith('-'))
                continue;
            if (script_index == -1)
                script_index = index;
            if (argument.isEmpty())
                continue;
            const QFileInfo candidate(QDir(directory).absoluteFilePath(argument));
            if (candidate.isFile()) {
                argument = canonical_path(candidate.absoluteFilePath());
                result.file_arguments.insert(index);
            }
        }
        result.script_identified = result.file_arguments.contains(script_index);
    }
    if (program == "flatpak" && result.flatpak_id.isEmpty()) {
        const auto run = command.indexOf("run");
        for (auto index = run + 1; run >= 0 && index < command.size(); ++index) {
            if (!command[index].startsWith('-')) {
                result.flatpak_id = command[index];
                break;
            }
        }
    } else if (program == "snap" && result.snap_name.isEmpty()) {
        const auto run = command.indexOf("run");
        for (auto index = run + 1; run >= 0 && index < command.size(); ++index) {
            if (!command[index].startsWith('-')) {
                result.snap_name = command[index].section('.', 0, 0);
                break;
            }
        }
    } else if (command.front().startsWith("/snap/bin/") && result.snap_name.isEmpty()) {
        result.snap_name = program.section('.', 0, 0);
    }
    return result;
}

QString process_executable(const QString &process_directory) {
    auto path = QFileInfo(process_directory + "/exe").symLinkTarget();
    if (path.endsWith(" (deleted)"))
        path.chop(10);
    return path.isEmpty() ? QString{} : canonical_path(path);
}

struct process_data {
    quint32 pid;
    QString directory;
    QString executable;
    const foradeck::process_file_reader &read_file;
    std::optional<QStringList> command;
    std::optional<QList<QByteArray>> flatpak;
    std::optional<QString> cwd;
    QHash<qsizetype, QString> argument_paths;

    process_data(quint32 pid, const QString &directory, const foradeck::process_file_reader &read_file)
        : pid(pid), directory(directory), executable(process_executable(directory)), read_file(read_file) {}

    const QStringList &arguments() {
        if (!command) {
            command.emplace();
            constexpr auto limit = 1024 * 1024;
            const auto contents = read_file(directory + "/cmdline", limit + 1);
            if (contents.size() <= limit && contents.endsWith('\0')) {
                auto parts = contents.split('\0');
                parts.removeLast();
                for (const auto &part : std::as_const(parts))
                    command->append(QString::fromLocal8Bit(part));
            }
        }
        return *command;
    }

    bool matches(const catalog_identity &identity, const bool for_termination) {
        if (identity.dbus_pid && pid == identity.dbus_pid)
            return true;
        if (!identity.flatpak_id.isEmpty()) {
            if (!flatpak)
                flatpak = read_file(directory + "/root/.flatpak-info", 64 * 1024).split('\n');
            return flatpak->contains("name=" + identity.flatpak_id.toUtf8());
        }
        if (!identity.snap_name.isEmpty())
            return executable.startsWith("/snap/" + identity.snap_name + '/');
        if (identity.executable.isEmpty() || identity.executable != executable)
            return false;
        if (!identity.interpreter)
            return true;
        if (for_termination && !identity.script_identified)
            return false;
        const auto &argv = arguments();
        if (argv.size() <= identity.arguments.size())
            return false;
        for (qsizetype index = 0; index < identity.arguments.size(); ++index) {
            const auto &expected = identity.arguments[index];
            const auto &actual = argv[index + 1];
            if (!identity.file_arguments.contains(index)) {
                if (actual != expected)
                    return false;
                continue;
            }
            const bool relative = QFileInfo(actual).isRelative();
            // A process can change its cwd, and a symlink can be retargeted after the interpreter read it.
            // Only a direct absolute argument is strong enough for a destructive action.
            if (for_termination && (relative || actual != expected))
                return false;
            if (!argument_paths.contains(index)) {
                if (relative && !cwd)
                    cwd = QFileInfo(directory + "/cwd").symLinkTarget();
                if (relative && cwd->isEmpty())
                    return false;
                const auto path = relative ? QDir(*cwd).filePath(actual) : actual;
                argument_paths.insert(index, QFileInfo(path).canonicalFilePath());
            }
            if (argument_paths.value(index) != expected)
                return false;
        }
        return true;
    }
};

QString desktop_escape(QString value) {
    value.replace('\\', "\\\\");
    value.replace('\n', "\\n");
    value.replace('\r', "\\r");
    value.replace('\t', "\\t");
    return value;
}

QString exec_quote(QString value) {
    value.replace('%', "%%");
    value.replace('\\', "\\\\");
    value.replace('"', "\\\"");
    value.replace('`', "\\`");
    value.replace('$', "\\$");
    return desktop_escape('"' + value + '"');
}

Heartbeat::process_sample read_process_sample(const quint32 pid, const bool memory, const bool cpu,
                                              QString *name = nullptr, quint32 *parent_pid = nullptr,
                                              const QDir &proc = QDir("/proc")) {
    Heartbeat::process_sample sample;
    sample.pid = pid;
    QFile stat_file(proc.filePath(QString::number(pid) + "/stat"));
    if (!stat_file.open(QIODevice::ReadOnly))
        return sample;
    const auto stat = stat_file.read(8192);
    // comm may itself contain spaces and parentheses; fields start after its final ')'.
    const auto end = stat.lastIndexOf(')');
    if (end < 0)
        return sample;
    const auto begin = stat.indexOf('(');
    if (name && begin >= 0 && end > begin)
        *name = QString::fromLocal8Bit(stat.sliced(begin + 1, end - begin - 1));
    const auto fields = stat.mid(end + 1).simplified().split(' ');
    if (fields.size() < 22)
        return sample;
    if (parent_pid)
        *parent_pid = fields[1].toUInt();
    bool valid = false;
    sample.start_time = fields[19].toULongLong(&valid);
    if (!valid)
        sample.start_time = 0;
    if (cpu) {
        bool user_valid = false, kernel_valid = false;
        const auto user = fields[11].toULongLong(&user_valid);
        const auto kernel = fields[12].toULongLong(&kernel_valid);
        const auto ticks = sysconf(_SC_CLK_TCK);
        if (user_valid && kernel_valid && ticks > 0)
            sample.cpu_seconds = (double(user) + double(kernel)) / double(ticks);
    }
    if (memory) {
        const auto pages = fields[21].toLongLong(&valid);
        const auto page_size = sysconf(_SC_PAGESIZE);
        if (valid && pages >= 0 && page_size > 0 && pages <= std::numeric_limits<qint64>::max() / page_size)
            sample.memory_bytes = pages * page_size;
    }
    return sample;
}

Heartbeat::package_energy package_counters() {
    // Only physical packages. Child zones (cores, uncore) and the MMIO mirror would double count.
    const QDir powercap("/sys/class/powercap");
    Heartbeat::package_energy result;
    for (const auto &zone : powercap.entryList({"intel-rapl:*"}, QDir::Dirs)) {
        if (zone.count(':') != 1)
            continue;
        QFile name(powercap.filePath(zone + "/name"));
        if (!name.open(QIODevice::ReadOnly) || !name.readLine(64).startsWith("package-"))
            continue;
        QFile energy(powercap.filePath(zone + "/energy_uj"));
        if (!energy.open(QIODevice::ReadOnly))
            return {};
        bool ok = false;
        const auto microjoules = energy.readLine(64).trimmed().toULongLong(&ok);
        if (!ok)
            return {};
        result.insert(zone, {microjoules / 1000000.0});
    }
    return result;
}

void read_system_cpu(Heartbeat::system_sample &sample) {
    const auto ticks = sysconf(_SC_CLK_TCK);
    QFile cpu("/proc/stat");
    if (ticks <= 0 || !cpu.open(QIODevice::ReadOnly))
        return;
    const auto fields = cpu.readLine(512).simplified().split(' ');
    if (fields.size() < 9 || fields.first() != "cpu")
        return;
    double total = 0;
    double idle = 0;
    // guest and guest_nice are already included in user and nice.
    for (int i = 1; i <= 8; ++i) {
        bool ok = false;
        const auto value = fields[i].toULongLong(&ok);
        if (!ok)
            return;
        total += double(value);
        if (i == 4 || i == 5)
            idle += double(value);
    }
    sample.cpu_seconds = total / double(ticks);
    sample.idle_seconds = idle / double(ticks);
}

void read_system_memory(Heartbeat::system_sample &sample) {
    QFile memory("/proc/meminfo");
    if (!memory.open(QIODevice::ReadOnly))
        return;
    qint64 total = -1;
    qint64 available = -1;
    for (const auto &line : memory.read(4096).split('\n')) {
        const auto fields = line.simplified().split(' ');
        if (fields.size() != 3 || fields[2] != "kB")
            continue;
        bool ok = false;
        const auto value = fields[1].toLongLong(&ok);
        if (!ok || value < 0 || value > std::numeric_limits<qint64>::max() / 1024)
            continue;
        if (fields[0] == "MemTotal:")
            total = value * 1024;
        if (fields[0] == "MemAvailable:")
            available = value * 1024;
    }
    if (available >= 0 && total >= available) {
        sample.total_memory_bytes = total;
        sample.memory_bytes = total - available;
    }
}

}

Heartbeat::system_sample Heartbeat::sample_indexing(const QSet<quint32> &pids, const bool memory, const bool cpu) {
    system_sample result;
    if (memory)
        read_system_memory(result);
    if (cpu)
        read_system_cpu(result);
    for (const auto pid : pids) {
        const auto reading = read_process_sample(pid, memory, cpu);
        if (reading.start_time)
            result.processes.append({reading, {}, {}, 0});
    }
    result.available = !result.processes.isEmpty();
    return result;
}

std::optional<quint64> Heartbeat::process_io_bytes(const process_sample &expected) {
    QFile file(QStringLiteral("/proc/%1/io").arg(expected.pid));
    if (!expected.start_time || !file.open(QIODevice::ReadOnly))
        return {};
    quint64 bytes = 0;
    int fields = 0;
    for (const auto &line : file.read(4096).split('\n')) {
        if (!line.startsWith("read_bytes:") && !line.startsWith("write_bytes:"))
            continue;
        bool ok = false;
        const auto count = line.mid(line.indexOf(':') + 1).trimmed().toULongLong(&ok);
        if (!ok || count > std::numeric_limits<quint64>::max() - bytes)
            return {};
        bytes += count;
        ++fields;
    }
    // The process may have exited and its PID may already belong to a different worker.
    if (fields != 2 || read_process_sample(expected.pid, false, false).start_time != expected.start_time)
        return {};
    return bytes;
}

Heartbeat::system_sample Heartbeat::sample_system(const bool memory, const bool cpu) {
    system_sample result;
    const QDir proc("/proc");
    if (!QFileInfo::exists("/proc/self/exe"))
        return result;
    if (memory)
        read_system_memory(result);
    if (cpu) {
        result.packages = package_counters();
        read_system_cpu(result);
    }
    // Linux /proc/<pid>/stat publishes start time in ticks since boot, including sleep.
    timespec boot{};
    const auto ticks = sysconf(_SC_CLK_TCK);
    if (ticks > 0 && clock_gettime(CLOCK_BOOTTIME, &boot) == 0)
        result.birth_cutoff =
            quint64(boot.tv_sec) * quint64(ticks) + quint64(boot.tv_nsec) * quint64(ticks) / 1000000000;
    for (const auto &entry : proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Unsorted)) {
        const auto pid = entry.toUInt();
        if (!pid)
            continue;
        QString name;
        quint32 parent_pid = 0;
        const auto reading = read_process_sample(pid, memory, cpu, &name, &parent_pid);
        if (!reading.start_time)
            continue;
        const auto path = QFileInfo(proc.filePath(entry + "/exe")).symLinkTarget();
        if (!path.isEmpty()) {
            if (read_process_sample(pid, false, false).start_time != reading.start_time)
                continue;
            name = QFileInfo(path).fileName();
        }
        name.removeIf([](QChar ch) { return ch.category() == QChar::Other_Control; });
        result.processes.append({reading, name.isEmpty() ? entry : name, path, parent_pid});
    }
    result.available = !result.processes.isEmpty();
    return result;
}

bool Heartbeat::can_control(quint32 pid, quint64 start_time, const QString &executable) {
    if (pid <= 1 || pid > std::numeric_limits<pid_t>::max() || pid == static_cast<quint32>(getpid()) || !start_time ||
        executable.isEmpty() || !geteuid())
        return false;
    const auto proc = QStringLiteral("/proc/") + QString::number(pid);
    struct stat owner {};
    if (::stat(QFile::encodeName(proc).constData(), &owner) || owner.st_uid != geteuid())
        return false;
    QFile groups(proc + "/cgroup");
    if (!groups.open(QIODevice::ReadOnly))
        return false;
    const auto membership = groups.read(8192);
    if (membership.isEmpty() || membership.contains("/system.slice/") || membership.contains(".service\n"))
        return false;
    const auto path = QFileInfo(proc + "/exe").symLinkTarget();
    return !path.isEmpty() && !path.endsWith(" (deleted)") && QFileInfo(path).canonicalFilePath() == executable &&
           read_process_sample(pid, false, false).start_time == start_time;
}

bool Heartbeat::terminate_one(quint32 pid, quint64 start_time, const QString &executable) {
    if (!can_control(pid, start_time, executable))
        return false;
    const auto descriptor = syscall(SYS_pidfd_open, pid, 0);
    if (descriptor < 0)
        return false;
    const auto cleanup = qScopeGuard([&] { close(static_cast<int>(descriptor)); });
    return can_control(pid, start_time, executable) &&
           syscall(SYS_pidfd_send_signal, descriptor, SIGKILL, nullptr, 0) == 0;
}

bool foradeck::script_process_matches(const std::uint32_t process_id, const std::filesystem::path &expected_path) {
    app_record record;
    record.path = path_text(expected_path);
    const process_file_reader read_file = read_process_data;
    const auto identity = application_identity(record, read_file);
    process_data process(process_id, "/proc/" + QString::number(process_id), read_file);
    return identity.script && process.matches(identity, false);
}

Heartbeat::process_snapshot foradeck::sample_catalog_processes(const QVector<app_record> &applications, bool memory,
                                                               bool cpu, bool for_termination, const QDir &proc,
                                                               const process_file_reader &read_file) {
    Heartbeat::process_snapshot result;
    QHash<QByteArray, QString> steam_paths;
    QVector<QPair<QString, catalog_identity>> identities;
    for (const auto &application : applications) {
        const auto path = Application::process_path(application);
        if (path.isEmpty())
            continue;
        if (Application::target_kind(application) == "steam") {
            steam_paths.insert("SteamAppId=" + application.path.toUtf8(), absolute_path(path));
            steam_paths.insert("SteamGameId=" + application.path.toUtf8(), absolute_path(path));
            continue;
        }
        try {
            identities.append({absolute_path(path), application_identity(application, read_file)});
        } catch (const std::exception &) {
            // A deleted or corrupted entry must not prevent monitoring the other applications.
        }
    }
    if (identities.isEmpty() && steam_paths.isEmpty())
        return {};
    for (const auto &name : proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        bool numeric = false;
        const auto pid = name.toUInt(&numeric);
        if (!numeric || !pid)
            continue;
        const auto directory = proc.filePath(name);
        const auto sample = read_process_sample(pid, memory, cpu, nullptr, nullptr, proc);
        if (!sample.start_time)
            continue;
        QSet<QString> matched_paths;
        // Proton's /proc/exe can name a Wine host; Steam identifies the game in its environment.
        if (!steam_paths.isEmpty()) {
            const auto entries = read_file(directory + "/environ", 64 * 1024).split('\0');
            for (qsizetype index = 0; index + 1 < entries.size(); ++index)
                if (const auto found = steam_paths.constFind(entries[index]); found != steam_paths.cend())
                    matched_paths.insert(*found);
        }
        if (!identities.isEmpty()) {
            process_data process(pid, directory, read_file);
            for (const auto &[path, identity] : identities) {
                if (!process.executable.isEmpty() && !matched_paths.contains(path) &&
                    process.matches(identity, for_termination))
                    matched_paths.insert(path);
            }
        }
        // Reject a PID that was recycled while identity and measurements were read.
        if (matched_paths.isEmpty() ||
            read_process_sample(pid, false, false, nullptr, nullptr, proc).start_time != sample.start_time)
            continue;
        for (const auto &path : matched_paths)
            result[normalized_path(path)].append(sample);
    }
    return result;
}

Heartbeat::process_snapshot Heartbeat::sample_processes(const QVector<app_record> &applications, const bool memory,
                                                        const bool cpu) {
    if (applications.isEmpty())
        return {};
    if (!QFileInfo("/proc/self/exe").exists())
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "The /proc filesystem is unavailable: process state is unknown.")
                .toStdString());
    return foradeck::sample_catalog_processes(applications, memory, cpu, false, QDir("/proc"), read_process_data);
}

void Heartbeat::terminate_application(const app_record &application) {
    const auto processes = sample_processes({application}, false, false);
    QStringList errors;
    for (auto it = processes.cbegin(); it != processes.cend(); ++it) {
        QVector<QPair<long, process_sample>> descriptors;
        const auto close_descriptors = qScopeGuard([&] {
            for (const auto &entry : descriptors)
                close(static_cast<int>(entry.first));
        });
        for (const auto &sample : it.value()) {
            if (sample.pid == static_cast<quint32>(getpid())) {
                errors.append(QCoreApplication::translate("Fora.Deck", "Fora.Deck cannot terminate itself here."));
                continue;
            }
            const auto fail = [&](const int error) {
                errors.append(QCoreApplication::translate("Fora.Deck", "PID %1: %2")
                                  .arg(sample.pid)
                                  .arg(QString::fromStdString(std::generic_category().message(error))));
            };
            // pidfds keep the signal attached to this process even if its PID is reused.
            const auto descriptor = syscall(SYS_pidfd_open, sample.pid, 0);
            if (descriptor < 0) {
                if (errno != ESRCH)
                    fail(errno);
                continue;
            }
            descriptors.append({descriptor, sample});
        }
        if (descriptors.isEmpty())
            continue;
        const auto verified =
            foradeck::sample_catalog_processes({application}, false, false, true, QDir("/proc"), read_process_data);
        QHash<quint32, quint64> start_times;
        for (const auto &sample : verified.value(it.key()))
            start_times.insert(sample.pid, sample.start_time);
        for (const auto &[descriptor, sample] : descriptors) {
            if (start_times.value(sample.pid) != sample.start_time) {
                errors.append(
                    QCoreApplication::translate("Fora.Deck", "PID %1: process identity could not be verified.")
                        .arg(sample.pid));
                continue;
            }
            if (syscall(SYS_pidfd_send_signal, descriptor, SIGKILL, nullptr, 0) < 0 && errno != ESRCH)
                errors.append(QCoreApplication::translate("Fora.Deck", "PID %1: %2")
                                  .arg(sample.pid)
                                  .arg(QString::fromStdString(std::generic_category().message(errno))));
        }
    }
    if (!errors.isEmpty())
        throw std::runtime_error(errors.join('\n').toStdString());
}

QByteArray Application::desktop_digest(const QString &path) {
    return QCryptographicHash::hash(desktop_contents(path), QCryptographicHash::Sha256);
}

QString Application::validate_desktop_launch(const app_record &record) {
    if (QFileInfo(record.path).suffix() != "desktop")
        return {};
    const auto entry = read_entry(record.path, record.approved_desktop_digest);
    if (!dbus_service(entry).isEmpty()) {
        if (can_activate_dbus(record))
            return {};
        // Launch overrides require Exec even when the desktop entry normally uses D-Bus.
        validate_entry_command(entry);
    }
    if (entry.flag("Terminal"))
        (void)terminal_command({});
    return record.working_directory.isEmpty() ? entry.values.value("Path") : QString{};
}

QString Application::new_instance_error(const app_record &record) {
    if (!file_target(record))
        return QCoreApplication::translate("Fora.Deck", "This target supports activation only.");
    if (QFileInfo(record.path).suffix() != "desktop") {
        if (executable_path(record.path).isEmpty())
            return QCoreApplication::translate("Fora.Deck",
                                               "The application executable is unavailable or is not executable.");
        return {};
    }
    try {
        const auto entry = read_entry(record.path);
        validate_entry(entry);
        if (entry.values.value("Exec").isEmpty())
            return QCoreApplication::translate("Fora.Deck",
                                               "Only activation is available: this desktop entry has no Exec command.");
        const auto command = entry_command(entry);
        if (executable_path(command.front()).isEmpty())
            return QCoreApplication::translate("Fora.Deck", "The executable specified by Exec is unavailable.");
    } catch (const std::exception &error) {
        return QString::fromUtf8(error.what());
    }
    return {};
}

qint64 Application::launch_application(const app_record &record, const launch_mode mode) {
    if (mode == launch_mode::activate_only)
        throw std::runtime_error(
            QCoreApplication::translate("Workspaces", "The existing window could not be activated.").toStdString());
    validate_launch_target(record);
    if (mode == launch_mode::elevated)
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "Elevation is only available on Windows").toStdString());
    if (!file_target(record)) {
        if (target_kind(record) != "steam")
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "This target is only supported on Windows").toStdString());
        if (mode == launch_mode::new_instance)
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "Steam targets support activation only").toStdString());
        if (!target_available(record))
            throw std::runtime_error(
                QCoreApplication::translate("Fora.Deck", "Steam installation directory is unavailable").toStdString());
        QProcess process;
        process.setProcessEnvironment(application_environment());
        process.setProgram("xdg-open");
        process.setArguments({"steam://run/" + record.path});
        if (!process.startDetached())
            throw std::runtime_error(process.errorString().toStdString());
        return 0;
    }
    QStringList command;
    QString directory = record.working_directory;
    if (QFileInfo(record.path).suffix() == "desktop") {
        const auto entry = read_entry(record.path, record.approved_desktop_digest);
        validate_entry(entry);
        if (mode != launch_mode::new_instance && can_activate_dbus(record) && activate_dbus(entry))
            return 0;
        command = entry_command(entry);
        command.append(user_arguments(record.arguments));
        if (directory.isEmpty())
            directory = entry.values.value("Path");
        if (entry.flag("Terminal"))
            command = terminal_command(command);
    } else {
        command.append(record.path);
        command.append(user_arguments(record.arguments));
        if (directory.isEmpty())
            directory = QFileInfo(record.path).absolutePath();
    }
    const auto executable = executable_path(command.takeFirst());
    if (executable.isEmpty())
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "The application executable is unavailable or is not executable.")
                .toStdString());
    if (!directory.isEmpty() && (!QFileInfo(directory).isAbsolute() || !QFileInfo(directory).isDir()))
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "The application working directory is unavailable.")
                .toStdString());
    QProcess process;
    process.setProcessEnvironment(application_environment());
    process.setProgram(executable);
    process.setArguments(command);
    if (!directory.isEmpty())
        process.setWorkingDirectory(directory);
    qint64 pid = 0;
    if (!process.startDetached(&pid))
        throw std::runtime_error(QCoreApplication::translate("Fora.Deck", "Could not launch the application: %1")
                                     .arg(process.errorString())
                                     .toStdString());
    return pid;
}

QString Application::observation_path(const app_record &record) {
    if (target_kind(record) != "desktop")
        return process_path(record);
    auto path = record.executable_path;
    if (QFileInfo(path).fileName() == "env") {
        // Old catalog entries store the wrapper as executable_path. Resolve the
        // shortcut itself without reading command lines from unrelated processes.
        if (!QFileInfo(record.path).isFile())
            return {};
        try {
            const auto entry = read_entry(record.path);
            auto command = entry_command(entry);
            auto directory = record.working_directory.isEmpty() ? entry.values.value("Path") : record.working_directory;
            auto search_path = qEnvironmentVariable("PATH");
            if (command.isEmpty() || QFileInfo(command.front()).fileName() != "env" ||
                !unwrap_environment(command, directory, search_path))
                return {};
            path = wrapped_executable(command.front(), directory, search_path);
        } catch (const std::exception &) {
            return {};
        }
    }
    // A shared runtime cannot identify a particular script or package. Check
    // the real executable as well, since /proc reports the resolved image.
    const auto runtime = [](const QString &name) {
        return shared_interpreter(name) || name == "env" || name == "flatpak" || name == "snap" || name == "busybox";
    };
    const QFileInfo program(path);
    if (runtime(program.fileName()) || path.startsWith("/snap/bin/") ||
        (program.isSymLink() && runtime(QFileInfo(program.canonicalFilePath()).fileName())))
        return {};
    return path;
}

QString Application::configured_arguments(const app_record &record) {
    if (target_kind(record) == "desktop")
        return read_entry(record.path).values.value("Exec") + ' ' + record.arguments;
    return record.arguments;
}

bool Application::is_application_file_candidate(const QFileInfo &info) {
    return info.suffix() == "desktop" || info.suffix().compare("appimage", Qt::CaseInsensitive) == 0 ||
           (info.isFile() && info.isExecutable());
}

app_record Application::resolve_application(const QString &path) {
    app_record result;
    result.discovery_source = path;
    result.path = absolute_path(path);
    const QFileInfo info(result.path);
    if (!info.isFile())
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "The application file is unavailable.").toStdString());
    if (info.suffix() == "desktop") {
        resolve_entry(result, read_entry(result.path));
    } else {
        if (!info.isExecutable())
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck",
                                            "The file is not executable. Use a .desktop shortcut, executable file, "
                                            "AppImage or script with executable permission.")
                    .toStdString());
        result.name = info.completeBaseName();
    }
    return result;
}

QStringList Application::discovery_directories(const discovery_sources &sources) {
    // System entries also depend on user desktop IDs which can mask them.
    if (sources.system)
        return application_directories();
    return sources.user ? QStringList{application_directories().front()} : QStringList{};
}

discovery_inventory Application::discover(const discovery_sources &sources, const std::atomic_bool &cancelled,
                                          const std::function<void(const discovery_progress &)> &progress) {
    const bool system_applications = sources.system;
    const bool user_applications = sources.user;
    if (progress)
        progress({-1, 0, 0, QCoreApplication::translate("Fora.Deck", "Preparing the XDG application list…")});
    QStringList entries;
    QSet<QString> desktop_ids;
    QHash<QString, discovery_source_kind> entry_sources;
    discovery_inventory inventory;
    auto &issues = inventory.issues;
    const auto directories = discovery_directories(sources);
    for (qsizetype index = 0; index < directories.size(); ++index) {
        const auto &directory = directories[index];
        const QFileInfo directory_info(directory);
        const auto source = index == 0 ? discovery_source_kind::xdg_user : discovery_source_kind::xdg_system;
        if (directory_info.isDir() && !directory_info.isReadable()) {
            inventory.incomplete_sources.insert(source);
            issues.append(discovery_issue{
                directory, QCoreApplication::translate("Fora.Deck", "Cannot access the application folder.")});
            continue;
        }
        QDirIterator files(directory, {"*.desktop"}, QDir::Files, QDirIterator::Subdirectories);
        while (files.hasNext()) {
            if (cancelled.load())
                return {};
            const auto path = files.next();
            auto desktop_id = QDir(directory).relativeFilePath(path);
            desktop_id.replace('/', '-');
            if (desktop_ids.contains(desktop_id)) {
                if ((index == 0 && user_applications) || (index > 0 && system_applications))
                    issues.append(discovery_issue{
                        path,
                        QCoreApplication::translate("Fora.Deck",
                                                    "An entry from a higher-priority source overrides this entry."),
                        discovery_issue_kind::duplicate});
                continue;
            }
            desktop_ids.insert(desktop_id);
            // Even a disabled source retains user override priority.
            if ((index == 0 && user_applications) || (index > 0 && system_applications)) {
                entries.append(path);
                entry_sources.insert(path, source);
            }
        }
    }
    for (const auto &directory : sources.folders) {
        const QFileInfo folder(directory);
        if (!folder.isAbsolute() || !folder.isDir() || !folder.isReadable() || folder.isSymLink()) {
            inventory.incomplete_sources.insert(discovery_source_kind::programs);
            issues.append(
                {directory, QCoreApplication::translate("Fora.Deck", "Cannot access the application folder.")});
            continue;
        }
        QDirIterator files(directory, {"*.desktop"}, QDir::Files | QDir::NoSymLinks);
        while (files.hasNext()) {
            if (cancelled.load())
                return {};
            const auto path = files.next();
            if (!entry_sources.contains(path)) {
                entries.append(path);
                entry_sources.insert(path, discovery_source_kind::programs);
            }
        }
    }
    for (qsizetype index = 0; index < entries.size(); ++index) {
        if (cancelled.load())
            return {};
        if (progress)
            progress({static_cast<int>(90.0 * index / entries.size()), index, entries.size(),
                      QCoreApplication::translate("Fora.Deck", "Checking .desktop entries")});
        try {
            app_record record;
            const auto entry = read_entry(entries[index], {}, &record.approved_desktop_digest);
            if (!visible_entry(entry)) {
                issues.append(discovery_issue{
                    entry.path,
                    QCoreApplication::translate(
                        "Fora.Deck",
                        "The entry is hidden, is not an application, or does not match the current desktop."),
                    discovery_issue_kind::skipped});
                continue;
            }
            record.path = record.discovery_source = entry.path;
            resolve_entry(record, entry);
            inventory.records.append(std::move(record));
        } catch (const std::exception &error) {
            inventory.incomplete_sources.insert(entry_sources.value(entries[index]));
            issues.append(discovery_issue{entries[index], QString::fromUtf8(error.what())});
        }
    }
    if (progress)
        progress({90, entries.size(), entries.size(),
                  QCoreApplication::translate("Fora.Deck", "Application checks complete")});
    if (sources.steam) {
        const auto first_issue = issues.size();
        inventory.records += discover_steam(issues, cancelled, progress);
        if (std::any_of(issues.cbegin() + first_issue, issues.cend(),
                        [](const discovery_issue &issue) { return issue.kind == discovery_issue_kind::error; }))
            inventory.incomplete_sources.insert(discovery_source_kind::steam);
    }
    return cancelled.load() ? discovery_inventory{} : inventory;
}

bool Application::discovery_incomplete_for(const app_record &record, const QSet<discovery_source_kind> &sources) {
    const auto kind = target_kind(record);
    if (kind == "steam")
        return sources.contains(discovery_source_kind::steam);
    if (kind != "desktop")
        return false;
    const auto directories = application_directories();
    const auto path = normalized_path(record.path);
    for (qsizetype index = 0; index < directories.size(); ++index)
        if (path.startsWith(normalized_path(directories[index]) + '/'))
            return sources.contains(index == 0 ? discovery_source_kind::xdg_user : discovery_source_kind::xdg_system);
    return false;
}

QVector<app_record> Application::discover_system(QVector<discovery_issue> &, const std::atomic_bool &,
                                                 const std::function<void(const discovery_progress &)> &) {
    return {};
}

bool Application::set_autostart(const bool enabled, QString &error) {
    QString executable;
    if (enabled) {
        try {
            executable = application_paths::appimage_file();
        } catch (const std::exception &failure) {
            error = QString::fromUtf8(failure.what());
            return false;
        }
        if (executable.isEmpty())
            executable = QCoreApplication::applicationFilePath();
    }
    const auto directory = xdg_home("XDG_CONFIG_HOME", "/.config") + "/autostart";
    if (!QDir().mkpath(directory)) {
        error = QCoreApplication::translate("Fora.Deck", "Could not create the XDG autostart folder.");
        return false;
    }
    const auto current = directory + "/io.github.ForaSource.ForaDeck.desktop";
    QSaveFile file(current);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        error = QCoreApplication::translate("Fora.Deck", "Could not open the autostart file: ") + file.errorString();
        return false;
    }
    const auto content = enabled ? "[Desktop Entry]\nType=Application\nName=Fora.Deck\nExec=" + exec_quote(executable) +
                                       " --background\nTerminal=false\n"
                                 : QString("[Desktop Entry]\nType=Application\nName=Fora.Deck\nHidden=true\n");
    const auto bytes = content.toUtf8();
    if (file.write(bytes) != bytes.size()) {
        error = QCoreApplication::translate("Fora.Deck", "Could not save XDG autostart: ") + file.errorString();
        return false;
    }
    const auto commit = [&] {
        if (file.commit())
            return true;
        error = QCoreApplication::translate("Fora.Deck", "Could not save XDG autostart: ") + file.errorString();
        return false;
    };

    const auto legacy = directory + "/io.github.LapplandJulia.XLibrary.desktop";
    QFile previous(legacy);
    if (!previous.exists())
        return commit();
    // Keep the legacy launcher discoverable until its enabled replacement is committed.
    QTemporaryDir backup(directory + "/.foradeck-XXXXXX");
    const auto saved = backup.filePath("previous");
    const bool had_current = QFileInfo::exists(current);
    if (!QFileInfo(previous).isFile() || !backup.isValid() ||
        (enabled ? had_current && !QFile::copy(current, saved) : !previous.rename(saved))) {
        error = QCoreApplication::translate("Fora.Deck", "Could not move the previous autostart entry.");
        return false;
    }
    if (enabled) {
        if (!commit())
            return false;
        if (previous.remove())
            return true;
        error = QCoreApplication::translate("Fora.Deck", "Could not move the previous autostart entry.");
        if (QFile::remove(current) && (!had_current || QFile::rename(saved, current)))
            return false;
    } else {
        if (commit())
            return true;
        if (previous.rename(legacy))
            return false;
    }
    backup.setAutoRemove(false);
    error += " " + QCoreApplication::translate("Fora.Deck", "Could not restore the previous autostart entry.");
    return false;
}

QProcessEnvironment Application::environment() {
    return application_environment();
}
QString Application::icon_name(const QString &path) {
    return localized_value(read_entry(path), "Icon");
}
QSet<quint32> Application::matching_processes(const app_record &record) {
    QSet<quint32> result;
    const auto processes = Heartbeat::sample_processes({record}, false, false);
    for (const auto &samples : processes)
        for (const auto &sample : samples)
            result.insert(sample.pid);
    return result;
}
