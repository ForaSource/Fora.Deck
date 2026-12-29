#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLibraryInfo>
#include <QPointer>
#include <utility>

#include "PluginProtocol.h"
#include "PluginRunner.h"

#ifdef Q_OS_WIN
#include <windows.h>

#include <aclapi.h>
#include <array>
#include <QTemporaryDir>
#include <QUuid>
#include <sddl.h>
#include <userenv.h>
#elif defined(Q_OS_LINUX)
#include <linux/close_range.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace {

using namespace plugin_protocol;

constexpr int startup_timeout_ms = 5000;
constexpr int heartbeat_interval_ms = 1000;
constexpr int heartbeat_timeout_ms = 4000;

#ifdef Q_OS_WIN
bool allow_runtime_read(const QString &path, PSID sid) {
    auto native = QDir::toNativeSeparators(path).toStdWString();
    PACL original = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetNamedSecurityInfoW(native.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &original,
                              nullptr, &descriptor) != ERROR_SUCCESS)
        return false;
    EXPLICIT_ACCESSW access{};
    access.grfAccessPermissions = FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
    access.grfAccessMode = SET_ACCESS;
    BuildTrusteeWithSidW(&access.Trustee, sid);
    PACL updated = nullptr;
    const bool success = SetEntriesInAclW(1, &access, original, &updated) == ERROR_SUCCESS &&
                         SetNamedSecurityInfoW(native.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                                               nullptr, updated, nullptr) == ERROR_SUCCESS;
    LocalFree(updated);
    LocalFree(descriptor);
    return success;
}

QString loaded_runtime_module(const QString &filename) {
    const auto name = filename.toStdWString();
    const HMODULE module = GetModuleHandleW(name.c_str());
    if (!module)
        return {};
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length == path.size())
        return {};
    return QString::fromWCharArray(path.data(), length);
}
#endif

} // namespace

struct PluginRunner::platform_state {
#ifdef Q_OS_WIN
    QTemporaryDir runtime{QDir::temp().filePath("foradeck-plugin-XXXXXX")};
    std::wstring profile_name = ("ForaDeck.Plugin." + QUuid::createUuid().toString(QUuid::Id128)).toStdWString();
    PSID sid = nullptr;
    HANDLE job = nullptr;
    QByteArray attribute_buffer;
    STARTUPINFOEXW startup{};
    SECURITY_CAPABILITIES capabilities{};
    SID_AND_ATTRIBUTES registry_capability{};
    DWORD package_policy = PROCESS_CREATION_ALL_APPLICATION_PACKAGES_OPT_OUT;
    DWORD child_policy = PROCESS_CREATION_CHILD_PROCESS_RESTRICTED;
    DWORD64 mitigation_policy = PROCESS_CREATION_MITIGATION_POLICY_PROHIBIT_DYNAMIC_CODE_ALWAYS_ON;
    std::array<HANDLE, 2> stdio{};

    ~platform_state() {
        if (job)
            CloseHandle(job);
        if (startup.lpAttributeList)
            DeleteProcThreadAttributeList(startup.lpAttributeList);
        LocalFree(registry_capability.Sid);
        if (sid) {
            FreeSid(sid);
            DeleteAppContainerProfile(profile_name.c_str());
        }
    }

    bool initialize(const QDir &application_dir) {
        if (!runtime.isValid() ||
            FAILED(CreateAppContainerProfile(profile_name.c_str(), L"Fora.Deck plugin worker",
                                             L"Fora.Deck plugin worker", nullptr, 0, &sid)) ||
            !allow_runtime_read(runtime.path(), sid))
            return false;

        const QDir bundle(runtime.path());
        const QDir qt_bin(QLibraryInfo::path(QLibraryInfo::BinariesPath));
        const auto copy = [&](const QString &name, const QString &source) {
            const auto destination = bundle.filePath(name);
            return QFile::copy(source, destination) && allow_runtime_read(destination, sid);
        };
        const auto stage_module = [&](const QString &name, bool required) {
            for (const auto &source :
                 {application_dir.filePath(name), qt_bin.filePath(name), loaded_runtime_module(name)}) {
                if (QFileInfo(source).isFile())
                    return copy(name, source);
            }
            return !required;
        };

        const QString qt_suffix = GetModuleHandleW(L"Qt6Cored.dll") ? "d.dll" : ".dll";
        const QString program = "foradeck-plugin-host.exe";
        if (!copy(program, application_dir.filePath(program)) || !stage_module("Qt6Core" + qt_suffix, true) ||
            !stage_module("Qt6Qml" + qt_suffix, true) || !stage_module("Qt6Network" + qt_suffix, true))
            return false;
        const QStringList optional_runtime = {"libgcc_s_seh-1.dll", "libgcc_s_dw2-1.dll",  "libgcc_s_sjlj-1.dll",
                                              "libstdc++-6.dll",    "libwinpthread-1.dll", "msvcp140.dll",
                                              "msvcp140_1.dll",     "msvcp140_2.dll",      "msvcp140_atomic_wait.dll",
                                              "vcruntime140.dll",   "vcruntime140_1.dll",  "msvcp140d.dll",
                                              "vcruntime140d.dll",  "vcruntime140_1d.dll", "ucrtbased.dll"};
        for (const auto &name : optional_runtime) {
            if (!stage_module(name, false))
                return false;
        }
        // Some Qt distributions ship separate ICU libraries. Their names include the ICU major version.
        for (const auto &directory : {application_dir, qt_bin}) {
            for (const auto &name : directory.entryList({"icu*.dll"}, QDir::Files)) {
                if (!bundle.exists(name) && !copy(name, directory.filePath(name)))
                    return false;
            }
        }

        job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags =
            JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_PROCESS_MEMORY |
            JOB_OBJECT_LIMIT_JOB_MEMORY | JOB_OBJECT_LIMIT_PROCESS_TIME | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
        limits.BasicLimitInformation.ActiveProcessLimit = 1;
        limits.BasicLimitInformation.PerProcessUserTimeLimit.QuadPart = cpu_seconds * 10000000;
        limits.ProcessMemoryLimit = memory_limit;
        limits.JobMemoryLimit = memory_limit;
        if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
            return false;

        SIZE_T bytes = 0;
        constexpr DWORD attribute_count = 6;
        InitializeProcThreadAttributeList(nullptr, attribute_count, 0, &bytes);
        if (!bytes)
            return false;
        attribute_buffer.resize(static_cast<qsizetype>(bytes));
        auto *attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_buffer.data());
        if (!InitializeProcThreadAttributeList(attributes, attribute_count, 0, &bytes))
            return false;
        startup.lpAttributeList = attributes;
        capabilities.AppContainerSid = sid;
        if (!ConvertStringSidToSidW(runtime_registry_sid, &registry_capability.Sid))
            return false;
        registry_capability.Attributes = SE_GROUP_ENABLED;
        capabilities.Capabilities = &registry_capability;
        capabilities.CapabilityCount = 1;
        return add_attribute(PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &capabilities, sizeof(capabilities)) &&
               add_attribute(PROC_THREAD_ATTRIBUTE_ALL_APPLICATION_PACKAGES_POLICY, &package_policy,
                             sizeof(package_policy)) &&
               add_attribute(PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY, &child_policy, sizeof(child_policy)) &&
               add_attribute(PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof(job)) &&
               add_attribute(PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, &mitigation_policy, sizeof(mitigation_policy));
    }

    bool add_attribute(DWORD_PTR kind, void *value, SIZE_T size) {
        return UpdateProcThreadAttribute(startup.lpAttributeList, 0, kind, value, size, nullptr, nullptr);
    }

    void set_startup(QProcess::CreateProcessArguments *args) {
        startup.StartupInfo = *args->startupInfo;
        stdio = {startup.StartupInfo.hStdInput, startup.StartupInfo.hStdOutput};
        if (!add_attribute(PROC_THREAD_ATTRIBUTE_HANDLE_LIST, stdio.data(), sizeof(stdio))) {
            // QProcess still calls CreateProcess after this modifier. Force it to fail before any code runs.
            args->applicationName = nullptr;
            args->arguments = nullptr;
            return;
        }
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.hStdError = INVALID_HANDLE_VALUE;
        args->startupInfo = &startup.StartupInfo;
        args->flags |= EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW;
        args->inheritHandles = TRUE;
    }
#endif
};

#ifdef Q_OS_LINUX
QStringList PluginRunner::launcher_paths(const QString &configured) {
    return configured.isEmpty() ? QStringList{"/usr/bin/bwrap", "/bin/bwrap"} : QStringList{configured};
}

QString PluginRunner::sandbox_launcher(const std::function<QString(const QString &)> &resolve) const {
    // A sandbox launcher runs before isolation. Do not accept it from the user's PATH.
    for (const auto &candidate : sandbox_launchers) {
        const QFileInfo file(candidate);
        const auto path = resolve                                ? resolve(candidate)
                          : file.isFile() && file.isExecutable() ? file.canonicalFilePath()
                                                                 : QString{};
        if (!path.isEmpty())
            return path;
    }
    return {};
}

namespace {
#ifdef FORADECK_BWRAP_EXECUTABLE
const QString configured_launcher = QStringLiteral(FORADECK_BWRAP_EXECUTABLE);
#else
const QString configured_launcher;
#endif
}

PluginRunner::PluginRunner(QObject *parent) : PluginRunner(launcher_paths(configured_launcher), parent) {
}

PluginRunner::PluginRunner(QStringList sandbox_launchers, QObject *parent)
    : QObject(parent), sandbox_launchers(std::move(sandbox_launchers)) {
#else
PluginRunner::PluginRunner(QObject *parent) : QObject(parent) {
#endif
    watchdog.setInterval(125);
    connect(&watchdog, &QTimer::timeout, this, &PluginRunner::check_worker);
    connect(&process, &QProcess::readyReadStandardOutput, this, &PluginRunner::receive);
    connect(&process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (state == runner_state::stopped || error == QProcess::Crashed)
            return;
        fail(error == QProcess::FailedToStart ? tr("The plugin sandbox could not start.")
                                              : tr("Communication with the plugin sandbox failed."));
    });
    connect(&process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus exit_status) {
        if (state == runner_state::stopped)
            return;
        if (state == runner_state::enclosing || code == sandbox_exit_code) {
#ifdef Q_OS_LINUX
            fail(tr("JavaScript plugin isolation failed. Check that Bubblewrap can create user namespaces."));
#else
            fail(tr("The plugin sandbox is unavailable or could not establish isolation."));
#endif
        } else if (exit_status == QProcess::NormalExit && code == script_exit_code) {
            fail(tr("The plugin script raised an exception."));
        } else {
            fail(tr("The plugin worker stopped unexpectedly."));
        }
    });
}

PluginRunner::~PluginRunner() {
    stop();
}

bool PluginRunner::rate_limit::accept(qsizetype size) {
    if (!window.isValid() || window.hasExpired(1000)) {
        window.start();
        frames = 0;
        bytes = 0;
    }
    if (frames >= max_messages_per_second || size > max_bytes_per_second - bytes)
        return false;
    ++frames;
    bytes += size;
    return true;
}

QString PluginRunner::configure_process() {
    const QDir application_dir(QCoreApplication::applicationDirPath());
    process.setStandardErrorFile(QProcess::nullDevice());
    QProcessEnvironment environment;
    environment.insert("QV4_FORCE_INTERPRETER", "1");
#ifdef Q_OS_WIN
    platform = std::make_unique<platform_state>();
    if (!platform->initialize(application_dir))
        return tr("The Windows plugin sandbox could not be initialized.");
    std::array<wchar_t, MAX_PATH> system_directory{};
    const auto count = GetSystemDirectoryW(system_directory.data(), static_cast<UINT>(system_directory.size()));
    if (count == 0 || count >= system_directory.size())
        return tr("The Windows plugin sandbox could not be initialized.");
    environment.insert("PATH", QString::fromWCharArray(system_directory.data(), count));
    environment.insert("SystemRoot", QFileInfo(environment.value("PATH")).path());
    // CreateProcess requires this entry when building the LPAC environment.
    environment.insert("LOCALAPPDATA", QDir::toNativeSeparators(platform->runtime.path()));
    process.setWorkingDirectory(platform->runtime.path());
    process.setProgram(QDir(platform->runtime.path()).filePath("foradeck-plugin-host.exe"));
    process.setCreateProcessArgumentsModifier([this](auto *args) { platform->set_startup(args); });
#elif defined(Q_OS_LINUX)
    const auto worker = QFileInfo(application_dir.filePath("foradeck-plugin-host")).canonicalFilePath();
    if (!QFileInfo(worker).isExecutable())
        return tr("The plugin worker is missing or not executable. Reinstall Fora.Deck.");
#if !((defined(__x86_64__) && !defined(__ILP32__)) || defined(__aarch64__))
    return tr("JavaScript plugin isolation is not supported on this Linux architecture.");
#endif
    const auto bwrap = sandbox_launcher();
    if (bwrap.isEmpty())
        return tr("Bubblewrap is missing or not executable. Install bubblewrap to run JavaScript plugins.");
    QStringList arguments = {"--unshare-all",
                             "--unshare-user",
                             "--disable-userns",
                             "--as-pid-1",
                             "--die-with-parent",
                             "--new-session",
                             "--uid",
                             "65534",
                             "--gid",
                             "65534",
                             "--clearenv",
                             "--setenv",
                             "LC_ALL",
                             "C",
                             "--setenv",
                             "QT_NO_GLIB",
                             "1",
                             "--setenv",
                             "QV4_FORCE_INTERPRETER",
                             "1"};
    for (const auto *path : {"/usr/lib", "/usr/lib64", "/lib", "/lib64"}) {
        if (QFileInfo(path).isDir())
            arguments << "--ro-bind" << path << path;
    }
    const auto deployed_libs = QFileInfo(application_dir.filePath("../lib")).canonicalFilePath();
    const auto qt_libs = QFileInfo(QLibraryInfo::path(QLibraryInfo::LibrariesPath)).canonicalFilePath();
    if (!deployed_libs.isEmpty())
        arguments << "--ro-bind" << deployed_libs << "/foradeck-lib";
    if (!qt_libs.isEmpty())
        arguments << "--ro-bind" << qt_libs << "/qt-lib";
    arguments << "--setenv" << "LD_LIBRARY_PATH" << "/foradeck-lib:/qt-lib" << "--ro-bind" << worker
              << "/foradeck-plugin-host" << "--remount-ro" << "/" << "--chdir" << "/" << "--"
              << "/foradeck-plugin-host";
    process.setProgram(bwrap);
    process.setWorkingDirectory("/");
    process.setArguments(arguments);
    process.setChildProcessModifier([] {
        if (syscall(SYS_close_range, 3U, ~0U, CLOSE_RANGE_CLOEXEC) != 0)
            _exit(sandbox_exit_code);
    });
#else
    return tr("JavaScript plugin isolation is not supported on this platform.");
#endif
    process.setProcessEnvironment(environment);
    return {};
}

bool PluginRunner::start(const QByteArray &script) {
    if (state != runner_state::stopped || process.state() != QProcess::NotRunning)
        return false;
    if (script.isEmpty() || script.size() > max_script_size) {
        emit failed(tr("The plugin script is empty or exceeds the size limit."));
        return false;
    }
    if (const auto error = configure_process(); !error.isEmpty()) {
        platform.reset();
        emit failed(error);
        return false;
    }
    script_bytes = script;
    state = runner_state::enclosing;
    ++generation;
    requests = {};
    replies = {};
    deadline.start();
    watchdog.start();
    const QPointer<PluginRunner> guard(this);
    process.start();
    return guard && state != runner_state::stopped;
}

void PluginRunner::stop() {
    if (state == runner_state::stopped)
        return;
    state = runner_state::stopped;
    watchdog.stop();
    input.clear();
    script_bytes.clear();
    ping.clear();
    if (process.state() != QProcess::NotRunning) {
        process.kill();
        process.waitForFinished(250);
    }
    platform.reset();
}

void PluginRunner::fail(const QString &reason) {
    stop();
    emit failed(reason);
}

bool PluginRunner::write_frame(const QByteArray &frame) {
    return !frame.isEmpty() && process.bytesToWrite() + frame.size() <= 2 * max_frame_size &&
           process.write(frame) == frame.size();
}

bool PluginRunner::send(const QJsonObject &message) {
    if (state != runner_state::loading && state != runner_state::ready)
        return false;
    const auto frame = frame_object(message);
    if (!replies.accept(frame.size()) || !write_frame(frame)) {
        fail(tr("The plugin exceeded its communication limits."));
        return false;
    }
    return true;
}

void PluginRunner::receive() {
    const QPointer<PluginRunner> guard(this);
    const quint64 current_generation = generation;
    while (state != runner_state::stopped && process.bytesAvailable() != 0) {
        input += process.read(max_frame_size + header_size - input.size());
        while (input.size() >= header_size) {
            const auto size = qFromBigEndian<quint32>(input.constData());
            if (size == 0 || size > max_frame_size) {
                fail(tr("The plugin worker sent an invalid message."));
                return;
            }
            if (input.size() < header_size + size)
                break;
            const auto document = QJsonDocument::fromJson(input.sliced(header_size, size));
            input.remove(0, header_size + size);
            if (!document.isObject()) {
                fail(tr("The plugin worker sent an invalid message."));
                return;
            }
            handle_frame(document.object(), size);
            if (!guard || state == runner_state::stopped || generation != current_generation)
                return;
        }
    }
}

void PluginRunner::handle_frame(const QJsonObject &message, qsizetype size) {
    const auto control = message.value("control");
    if (state == runner_state::enclosing && message.size() == 1 && control == "isolated") {
        state = runner_state::loading;
        deadline.restart();
        const auto frame =
            frame_object({{"control", "load"}, {"source", QString::fromLatin1(script_bytes.toBase64())}});
        script_bytes.clear();
        if (!write_frame(frame))
            fail(tr("The plugin script could not be sent to the sandbox."));
        return;
    }
    if (state == runner_state::loading && message.size() == 1 && control == "ready") {
        state = runner_state::ready;
        deadline.restart();
        emit ready();
        return;
    }
    if (state == runner_state::ready && message.size() == 2 && control == "pong" && !ping.isEmpty() &&
        message.value("nonce") == ping) {
        ping.clear();
        deadline.restart();
        return;
    }
    const auto id = message.value("id").toString();
    const auto method = message.value("method").toString();
    if ((state != runner_state::loading && state != runner_state::ready) || message.size() != 3 || id.isEmpty() ||
        id.size() > 20 || method.isEmpty() || method.size() > 64 || !message.value("params").isObject()) {
        fail(tr("The plugin worker sent an invalid message."));
        return;
    }
    if (size > max_request_size || !requests.accept(size)) {
        fail(tr("The plugin exceeded its communication limits."));
        return;
    }
    emit this->message(message);
}

void PluginRunner::check_worker() {
    if (state != runner_state::ready) {
        if (state != runner_state::stopped && deadline.hasExpired(startup_timeout_ms))
            fail(tr("The plugin worker did not start in time."));
        return;
    }
    if (!ping.isEmpty()) {
        if (deadline.hasExpired(heartbeat_timeout_ms))
            fail(tr("The plugin worker stopped responding."));
        return;
    }
    if (deadline.hasExpired(heartbeat_interval_ms)) {
        ping = QString::number(++sequence);
        if (!write_frame(frame_object({{"control", "ping"}, {"nonce", ping}})))
            fail(tr("The plugin worker stopped responding."));
    }
}
