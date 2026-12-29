#include <cerrno>
#include <cstdio>
#include <QCoreApplication>
#include <QEventLoop>
#include <QJSEngine>
#include <QJSValue>
#include <QStringList>

#include "PluginProtocol.h"

#ifdef Q_OS_WIN
#include <windows.h>
#include <fcntl.h>

#include <io.h>
#include <sddl.h>
#include <string>
#elif defined(Q_OS_LINUX)
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cstddef>
#endif

namespace {

using namespace plugin_protocol;

// The Qt wrapper remains inside this closure. Script code receives only the frozen API.
constexpr auto bootstrap = R"JS(
(function (pipe, scope) {
    'use strict';
    const stringify = JSON.stringify;
    const parse = JSON.parse;
    const freeze = Object.freeze;
    const mapGet = Function.call.bind(Map.prototype.get);
    const mapSet = Function.call.bind(Map.prototype.set);
    const mapDelete = Function.call.bind(Map.prototype.delete);
    const mapValues = Function.call.bind(Map.prototype.values);
    const snapshot = Array.from;
    const PromiseConstructor = Promise;
    const ErrorConstructor = Error;
    const TypeErrorConstructor = TypeError;
    const toString = String;
    const pending = new Map();
    const subscriptions = new Map();
    let requestId = 0;
    let subscriptionId = 0;
    let pendingCount = 0;
    let subscriptionCount = 0;

    function failure(code, details) {
        const error = new ErrorConstructor(code);
        Object.defineProperty(error, 'code', {value: code, enumerable: true});
        if (details && typeof details.path === 'string' && typeof details.reason === 'string') {
            Object.defineProperty(error, 'path', {value: details.path, enumerable: true});
            Object.defineProperty(error, 'reason', {value: details.reason, enumerable: true});
        }
        return error;
    }

    function request(method, params) {
        return new PromiseConstructor((resolve, reject) => {
            if (pendingCount >= 32) {
                reject(failure('resource_limit'));
                return;
            }
            const id = toString(++requestId);
            let payload;
            try {
                payload = stringify({id, method, params});
            } catch (_) {
                reject(failure('invalid_argument'));
                return;
            }
            if (!pipe.send(payload)) {
                reject(failure('resource_limit'));
                return;
            }
            mapSet(pending, id, {resolve, reject});
            ++pendingCount;
        });
    }

    function subscribe(event, handler) {
        if (typeof handler !== 'function')
            throw new TypeErrorConstructor('Expected an event handler');
        if (subscriptionCount >= 128)
            throw failure('resource_limit');
        let handlers = mapGet(subscriptions, event);
        if (!handlers) {
            handlers = new Map();
            mapSet(subscriptions, event, handlers);
        }
        const id = ++subscriptionId;
        mapSet(handlers, id, {id, handler});
        ++subscriptionCount;
        return () => {
            if (mapDelete(handlers, id))
                --subscriptionCount;
        };
    }

    function collection(name) {
        return freeze({
            list: (options = {}) => request(name + '.list', {options}),
            count: (options = {}) => request(name + '.count', {options}),
            get: (id) => request(name + '.get', {id}),
            proposeCreate: (draft) => request(name + '.proposeCreate', {draft}),
            proposeUpdate: (target, patch) => request(name + '.proposeUpdate', {target, patch}),
            proposeRemove: (target) => request(name + '.proposeRemove', {target}),
            onChanged: (handler) => subscribe(name + '.changed', handler)
        });
    }

    Object.defineProperty(scope, 'foradeck', {value: freeze({
        describe: () => request('describe', {}),
        catalog: freeze({
            applications: collection('catalog.applications'),
            tags: collection('catalog.tags'),
            savedFilters: collection('catalog.savedFilters')
        }),
        workspaces: collection('workspaces'),
        scenarios: collection('scenarios'),
        ui: freeze({
            validate: (changes) => request('ui.validate', {changes}),
            publish: (changes) => request('ui.publish', {changes}),
            themes: freeze({publish: (theme) => request('ui.themes.publish', {theme})}),
            regions: freeze({publishLayout: (region, layout) => request('ui.regions.publishLayout', {region, layout})}),
            panels: freeze({
                publish: (panel) => request('ui.panels.publish', {panel}),
                update: (patch) => request('ui.panels.update', {patch}),
                onInteraction: (handler) => subscribe('ui.panels.interaction', handler)
            }),
            pages: freeze({
                publish: (id, page) => request('ui.pages.publish', {id, page}),
                update: (id, patch) => request('ui.pages.update', {id, patch}),
                onInteraction: (handler) => subscribe('ui.pages.interaction', handler)
            })
        })
    })});

    return function (frame) {
        const message = parse(frame);
        if (typeof message.id === 'string') {
            const promise = mapGet(pending, message.id);
            if (!promise)
                return;
            mapDelete(pending, message.id);
            --pendingCount;
            if (message.error)
                promise.reject(failure(message.error.code, message.error));
            else
                promise.resolve(message.result);
        } else {
            const handlers = mapGet(subscriptions, message.event);
            if (!handlers)
                return;
            for (const {id, handler} of snapshot(mapValues(handlers))) {
                if (mapGet(handlers, id))
                    handler(message.data);
            }
        }
    };
})
)JS";

bool transfer_bytes(char *buffer, qsizetype size, bool read_from_host) {
    while (size > 0) {
#ifdef Q_OS_WIN
        const auto count = static_cast<unsigned int>(size);
        const int transferred = read_from_host ? _read(0, buffer, count) : _write(1, buffer, count);
#else
        const auto count = static_cast<size_t>(size);
        const ssize_t transferred =
            read_from_host ? read(STDIN_FILENO, buffer, count) : write(STDOUT_FILENO, buffer, count);
#endif
        if (transferred < 0 && errno == EINTR)
            continue;
        if (transferred <= 0)
            return false;
        buffer += transferred;
        size -= transferred;
    }
    return true;
}

bool write_frame(QByteArray frame) {
    return !frame.isEmpty() && transfer_bytes(frame.data(), frame.size(), false);
}

QByteArray read_frame() {
    char header[header_size];
    if (!transfer_bytes(header, header_size, true))
        return {};
    const auto size = qFromBigEndian<quint32>(header);
    if (size == 0 || size > max_frame_size)
        return {};
    QByteArray frame(size, Qt::Uninitialized);
    return transfer_bytes(frame.data(), frame.size(), true) ? frame : QByteArray{};
}

class ScriptPipe final : public QObject {
    Q_OBJECT

public:
    Q_INVOKABLE bool send(const QString &json) {
        if (json.size() > max_request_size)
            return false;
        const auto bytes = json.toUtf8();
        return bytes.size() <= max_request_size && write_frame(frame_json(bytes));
    }
};

#ifdef Q_OS_WIN
QByteArray token_info(HANDLE token, TOKEN_INFORMATION_CLASS info_class) {
    DWORD size = 0;
    if (GetTokenInformation(token, info_class, nullptr, 0, &size) || GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
        size == 0 || size > 4096)
        return {};
    QByteArray info(size, Qt::Uninitialized);
    return GetTokenInformation(token, info_class, info.data(), size, &size) ? info : QByteArray{};
}

bool access_matches(HANDLE token, const wchar_t *sddl, bool expected_grant) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &descriptor, nullptr))
        return false;
    GENERIC_MAPPING mapping{1, 2, 4, 7};
    PRIVILEGE_SET privileges{};
    DWORD privilege_size = sizeof(privileges);
    DWORD access = 0;
    BOOL granted = FALSE;
    const bool success =
        AccessCheck(descriptor, token, 1, &mapping, &privileges, &privilege_size, &access, &granted) != FALSE;
    LocalFree(descriptor);
    return success && (granted != FALSE) == expected_grant;
}

bool is_less_privileged(HANDLE token) {
    // Test the effective opt-out independently of token information classes unsupported by some Windows releases.
    const auto identity = token_info(token, TokenAppContainerSid);
    if (identity.size() < static_cast<qsizetype>(sizeof(TOKEN_APPCONTAINER_INFORMATION)))
        return false;
    const auto sid = reinterpret_cast<const TOKEN_APPCONTAINER_INFORMATION *>(identity.constData())->TokenAppContainer;
    LPWSTR sid_string = nullptr;
    if (!sid || !ConvertSidToStringSidW(sid, &sid_string))
        return false;
    const auto control = L"O:SYG:SYD:(A;;0x1;;;WD)(A;;0x1;;;" + std::wstring(sid_string) + L")";
    LocalFree(sid_string);

    HANDLE identification = nullptr;
    if (!DuplicateToken(token, SecurityIdentification, &identification))
        return false;
    const bool isolated = access_matches(identification, control.c_str(), true) &&
                          access_matches(identification, L"O:SYG:SYD:(A;;0x1;;;WD)(A;;0x1;;;AC)", false);
    CloseHandle(identification);
    return isolated;
}

bool has_only_runtime_capability(HANDLE token) {
    const auto info = token_info(token, TokenCapabilities);
    if (info.size() < static_cast<qsizetype>(sizeof(TOKEN_GROUPS)))
        return false;
    const auto *capabilities = reinterpret_cast<const TOKEN_GROUPS *>(info.constData());
    PSID expected = nullptr;
    if (capabilities->GroupCount != 1 || !ConvertStringSidToSidW(runtime_registry_sid, &expected))
        return false;
    const bool match =
        EqualSid(capabilities->Groups[0].Sid, expected) && (capabilities->Groups[0].Attributes & SE_GROUP_ENABLED) != 0;
    LocalFree(expected);
    return match;
}

bool verify_launch_sandbox() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &token))
        return false;
    DWORD app_container = 0;
    DWORD returned = 0;
    const bool is_lpac =
        GetTokenInformation(token, TokenIsAppContainer, &app_container, sizeof(app_container), &returned) &&
        app_container && is_less_privileged(token) && has_only_runtime_capability(token);
    CloseHandle(token);

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION job{};
    constexpr DWORD required_limits = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS |
                                      JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_PROCESS_TIME;
    return is_lpac &&
           QueryInformationJobObject(nullptr, JobObjectExtendedLimitInformation, &job, sizeof(job), nullptr) &&
           (job.BasicLimitInformation.LimitFlags & required_limits) == required_limits &&
           job.BasicLimitInformation.ActiveProcessLimit == 1 && job.ProcessMemoryLimit <= memory_limit &&
           job.BasicLimitInformation.PerProcessUserTimeLimit.QuadPart <= static_cast<LONGLONG>(cpu_seconds * 10000000);
}

bool prepare_worker() {
    if (!verify_launch_sandbox() ||
        !SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32))
        return false;
    return _setmode(0, _O_BINARY) != -1 && _setmode(1, _O_BINARY) != -1;
}

bool restrict_worker() {
    return true;
}
#elif defined(Q_OS_LINUX)
bool prepare_worker() {
    if (getpid() != 1 || getuid() != 65534 || getgid() != 65534 || prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1 ||
        prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) != 0)
        return false;

    const struct rlimit memory {
        memory_limit, memory_limit
    };
    const struct rlimit cpu {
        cpu_seconds, cpu_seconds
    };
    const struct rlimit core {
        0, 0
    };
    return setrlimit(RLIMIT_AS, &memory) == 0 && setrlimit(RLIMIT_CPU, &cpu) == 0 &&
           setrlimit(RLIMIT_CORE, &core) == 0 && syscall(SYS_close_range, 2U, ~0U, 0U) == 0;
}

bool restrict_worker() {
#if defined(__x86_64__) && !defined(__ILP32__)
    constexpr quint32 arch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
    constexpr quint32 arch = AUDIT_ARCH_AARCH64;
#else
    return false;
#endif
#if (defined(__x86_64__) && !defined(__ILP32__)) || defined(__aarch64__)
    // Load only after Qt and the trusted bridge are initialized, before the first byte of plugin code.
    // Calls that create processes, open files or sockets, or alter namespaces have no allow rule.
#define ALLOW_SYSCALL(name)                                                                                            \
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_##name, 0, 1), BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)
    constexpr quint32 denied = SECCOMP_RET_ERRNO | EPERM;
    struct sock_filter rules[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, arch, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_mmap, 1, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_mprotect, 0, 4),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[2])),
        BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, PROT_EXEC, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, denied),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        ALLOW_SYSCALL(read),
        ALLOW_SYSCALL(write),
        ALLOW_SYSCALL(close),
        ALLOW_SYSCALL(fstat),
        ALLOW_SYSCALL(brk),
        ALLOW_SYSCALL(munmap),
        ALLOW_SYSCALL(mremap),
        ALLOW_SYSCALL(madvise),
        ALLOW_SYSCALL(futex),
        ALLOW_SYSCALL(getrandom),
        ALLOW_SYSCALL(getpid),
        ALLOW_SYSCALL(gettid),
        ALLOW_SYSCALL(clock_gettime),
        ALLOW_SYSCALL(gettimeofday),
        ALLOW_SYSCALL(sched_yield),
        ALLOW_SYSCALL(ppoll),
#ifdef __NR_poll
        ALLOW_SYSCALL(poll),
#endif
        ALLOW_SYSCALL(rt_sigaction),
        ALLOW_SYSCALL(rt_sigprocmask),
        ALLOW_SYSCALL(rt_sigreturn),
        ALLOW_SYSCALL(restart_syscall),
        ALLOW_SYSCALL(exit),
        ALLOW_SYSCALL(exit_group),
        BPF_STMT(BPF_RET | BPF_K, denied),
    };
#undef ALLOW_SYSCALL
    const struct sock_fprog filter {
        static_cast<unsigned short>(sizeof(rules) / sizeof(rules[0])), rules
    };
    return syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &filter) == 0;
#endif
}
#endif

int run_worker(QJSEngine &engine, const QJSValue &dispatch) {
    if (!write_frame(frame_object({{"control", "isolated"}})))
        return protocol_exit_code;
    const auto startup = QJsonDocument::fromJson(read_frame()).object();
    if (startup.size() != 2 || startup.value("control") != "load" || !startup.value("source").isString())
        return protocol_exit_code;
    const auto decoded = QByteArray::fromBase64Encoding(startup.value("source").toString().toLatin1(),
                                                        QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded || decoded.decoded.isEmpty() || decoded.decoded.size() > max_script_size ||
        !decoded.decoded.isValidUtf8() || decoded.decoded.contains('\0'))
        return protocol_exit_code;

    QStringList trace;
    engine.evaluate(QString::fromUtf8(decoded.decoded), "plugin.js", 1, &trace);
    if (!trace.isEmpty())
        return script_exit_code;
    QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    if (!write_frame(frame_object({{"control", "ready"}})))
        return protocol_exit_code;

    for (auto frame = read_frame(); !frame.isEmpty(); frame = read_frame()) {
        const auto message = QJsonDocument::fromJson(frame).object();
        if (message.size() == 2 && message.value("control") == "ping" && message.value("nonce").isString()) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            if (!write_frame(frame_object({{"control", "pong"}, {"nonce", message.value("nonce")}})))
                return protocol_exit_code;
            continue;
        }
        const bool reply =
            message.value("id").isString() && (message.contains("result") || message.value("error").isObject());
        const bool event = message.value("event").isString() && message.value("data").isObject();
        if (message.size() != 2 || (!reply && !event))
            return protocol_exit_code;
        const auto result = dispatch.call({QJSValue(QString::fromUtf8(frame))});
        if (result.isError() || engine.hasError())
            return script_exit_code;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    return 0;
}

} // namespace

int main(int argc, char **argv) {
    if (!prepare_worker())
        return plugin_protocol::sandbox_exit_code;
    qputenv("QV4_FORCE_INTERPRETER", "1");
    const QCoreApplication application(argc, argv);
    ScriptPipe pipe;
    QJSEngine engine;
    QJSEngine::setObjectOwnership(&pipe, QJSEngine::CppOwnership);
    auto factory = engine.evaluate(QString::fromLatin1(bootstrap));
    const auto dispatch = factory.call({engine.newQObject(&pipe), engine.globalObject()});
    if (!dispatch.isCallable() || !restrict_worker())
        return plugin_protocol::sandbox_exit_code;
    return run_worker(engine, dispatch);
}

#include "PluginScriptHost.moc"
