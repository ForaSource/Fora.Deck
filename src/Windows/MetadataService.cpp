#include <windows.h>

#include <aclapi.h>
#include <atomic>
#include <cstring>
#include <msi.h>
#include <msiquery.h>
#include <mutex>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QScopeGuard>
#include <QVersionNumber>
#include <shlobj.h>
#include <softpub.h>
#include <wincrypt.h>
#include <winsvc.h>
#include <wintrust.h>

#include "MetadataService.h"
#include "ServicePipe.h"

#ifdef FORADECK_LOCAL_SERVICE
#include <service_package.h>
#endif

namespace {
using namespace service_pipe;
using namespace metadata_service;
using namespace std::chrono_literals;
constexpr wchar_t upgrade_code[] = L"{0835AA54-F37B-4A26-99E1-F3CE5382AFD5}";
std::atomic_bool opted_in{false};
using service_handle = std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, decltype(&CloseServiceHandle)>;

bool machine_authority(PSID sid) {
    if (!sid || !IsValidSid(sid))
        return false;
    if (IsWellKnownSid(sid, WinLocalSystemSid) || IsWellKnownSid(sid, WinBuiltinAdministratorsSid))
        return true;
    // Program Files normally belongs to Windows Modules Installer.
    alignas(DWORD) static const auto installer = [] {
        std::array<unsigned char, SECURITY_MAX_SID_SIZE> value{};
        wchar_t domain[256]{};
        DWORD length = static_cast<DWORD>(value.size()), capacity = std::size(domain);
        SID_NAME_USE kind{};
        if (!LookupAccountNameW(nullptr, L"NT SERVICE\\TrustedInstaller", value.data(), &length, domain, &capacity,
                                &kind))
            value.fill(0);
        return value;
    }();
    return installer[0] != 0 && EqualSid(sid, const_cast<unsigned char *>(installer.data()));
}

bool machine_owned(HANDLE file) {
    PSID owner = nullptr;
    PACL acl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetSecurityInfo(file, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr,
                        &acl, nullptr, &descriptor) != ERROR_SUCCESS)
        return false;
    const auto release = qScopeGuard([&] { LocalFree(descriptor); });
    if (!machine_authority(owner) || !acl || !IsValidAcl(acl))
        return false;
    // Check who can replace the object, not just whether this client can write it.
    constexpr DWORD mutations = GENERIC_ALL | GENERIC_WRITE | WRITE_DAC | WRITE_OWNER | DELETE | FILE_DELETE_CHILD |
                                FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA;
    for (DWORD i = 0; i < acl->AceCount; ++i) {
        void *raw = nullptr;
        if (!GetAce(acl, i, &raw))
            return false;
        const auto *header = static_cast<ACE_HEADER *>(raw);
        if ((header->AceFlags & INHERIT_ONLY_ACE) || header->AceType == ACCESS_DENIED_ACE_TYPE)
            continue;
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE || header->AceSize < sizeof(ACCESS_ALLOWED_ACE))
            return false;
        auto *allow = static_cast<ACCESS_ALLOWED_ACE *>(raw);
        if ((allow->Mask & mutations) && !machine_authority(&allow->SidStart))
            return false;
    }
    return true;
}

std::wstring program_files() {
    PWSTR programs = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFilesX64, KF_FLAG_DEFAULT, nullptr, &programs)))
        return {};
    const auto release = qScopeGuard([&] { CoTaskMemFree(programs); });
    return programs;
}

class ServiceLocation {
    std::vector<handle> ancestors;

public:
    bool check(action operation) {
        const auto programs = program_files();
        if (programs.size() < 4 || programs[1] != L':' || programs[2] != L'\\' ||
            GetDriveTypeW(programs.substr(0, 3).c_str()) != DRIVE_FIXED)
            return false;
        const auto directory = programs + L"\\Fora.Service";
        for (auto end = directory.find(L'\\', 3);; end = directory.find(L'\\', end + 1)) {
            const bool last = end == std::wstring::npos;
            // Windows Installer needs to replace the service directory on upgrade.
            // Its parent remains locked and only administrators can modify that parent.
            handle folder(CreateFileW(directory.substr(0, end).c_str(), FILE_READ_ATTRIBUTES | READ_CONTROL,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | (last ? FILE_SHARE_DELETE : 0), nullptr,
                                      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                                      nullptr));
            if (folder.get() == INVALID_HANDLE_VALUE) {
                const auto error = GetLastError();
                return last && operation != action::update &&
                       (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
            }
            BY_HANDLE_FILE_INFORMATION info{};
            if (!GetFileInformationByHandle(folder.get(), &info) ||
                !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || !machine_owned(folder.get()))
                return false;
            // The final directory must close before MSI can recreate it in a major upgrade.
            if (last)
                return operation != action::install;
            ancestors.push_back(std::move(folder));
        }
    }
};

bool matches_digest(HANDLE file, const QByteArray &expected) {
    LARGE_INTEGER length{};
    if (expected.size() != 64 || !GetFileSizeEx(file, &length) || length.QuadPart <= 0 ||
        length.QuadPart > 64 * 1024 * 1024)
        return false;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    std::array<char, 32768> chunk{};
    DWORD count = 0;
    do {
        if (!ReadFile(file, chunk.data(), static_cast<DWORD>(chunk.size()), &count, nullptr))
            return false;
        hash.addData(QByteArrayView(chunk.data(), count));
    } while (count);
    return SetFilePointerEx(file, {}, nullptr, FILE_BEGIN) && hash.result().toHex() == expected;
}

#ifdef FORADECK_LOCAL_SERVICE
constexpr auto package_hash = local_service::package_hash;

// A development certificate is never added to the Windows trust store. The client itself
// pins the signer and checks a detached CMS signature over the exact signed MSI and EXE.
bool local_signature() {
    const auto signature = QByteArray::fromBase64(local_service::signature, QByteArray::AbortOnBase64DecodingErrors);
    const auto manifest = QByteArray("Fora.Service|" FORADECK_SERVICE_VERSION "|") + local_service::package_hash + '|' +
                          local_service::image_hash;
    const auto *message = reinterpret_cast<const BYTE *>(manifest.constData());
    DWORD size = static_cast<DWORD>(manifest.size());
    CRYPT_VERIFY_MESSAGE_PARA options{};
    options.cbSize = sizeof(options);
    options.dwMsgAndCertEncodingType = X509_ASN_ENCODING | PKCS_7_ASN_ENCODING;
    PCCERT_CONTEXT signer = nullptr;
    if (signature.isEmpty() ||
        !CryptVerifyDetachedMessageSignature(&options, 0, reinterpret_cast<const BYTE *>(signature.constData()),
                                             static_cast<DWORD>(signature.size()), 1, &message, &size, &signer) ||
        !signer)
        return false;
    const auto release = qScopeGuard([&] { CertFreeCertificateContext(signer); });
    const auto der = QByteArrayView(reinterpret_cast<const char *>(signer->pbCertEncoded), signer->cbCertEncoded);
    return CertVerifyTimeValidity(nullptr, signer->pCertInfo) == 0 &&
           QCryptographicHash::hash(der, QCryptographicHash::Sha256).toHex() == local_service::certificate_hash;
}
#else
constexpr auto package_hash = FORADECK_SERVICE_MSI_SHA256;
#endif

bool authentic(const std::wstring &path, HANDLE file) {
    WINTRUST_FILE_INFO signed_file{};
    signed_file.cbStruct = sizeof(signed_file);
    signed_file.pcwszFilePath = path.c_str();
    signed_file.hFile = file;
    WINTRUST_DATA data{};
    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &signed_file;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT;
    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const auto owner = reinterpret_cast<HWND>(INVALID_HANDLE_VALUE);
    const auto trusted = WinVerifyTrust(owner, &policy, &data) == ERROR_SUCCESS;
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(owner, &policy, &data);
    return trusted;
}

bool verify_image(const std::wstring &path, HANDLE file) {
#ifdef FORADECK_LOCAL_SERVICE
    if (matches_digest(file, local_service::image_hash))
        return local_signature();
#endif
    // A locally built client can also use an installed, trusted production service.
    return authentic(path, file);
}

// Reuse only signature validation of an unchanged, already-running image. SCM configuration,
// directory/file ACLs, peer PID and pipe ownership are checked anew for each connection.
bool trusted_image(const std::wstring &path, HANDLE image, DWORD running_pid) {
    if (!machine_owned(image))
        return false;
    FILE_ID_INFO id{};
    FILE_BASIC_INFO basic{};
    LARGE_INTEGER size{};
    if (!running_pid || !GetFileInformationByHandleEx(image, FileIdInfo, &id, sizeof(id)) ||
        !GetFileInformationByHandleEx(image, FileBasicInfo, &basic, sizeof(basic)) || !GetFileSizeEx(image, &size))
        return verify_image(path, image);
    struct signature {
        DWORD pid;
        FILE_ID_INFO file;
        LONGLONG created, changed, written, length;
        clock_type::time_point expires;
    };
    static std::mutex guard;
    static signature recent{};
    const auto now = clock_type::now();
    {
        std::lock_guard lock(guard);
        if (now < recent.expires && running_pid == recent.pid && !std::memcmp(&id, &recent.file, sizeof(id)) &&
            recent.created == basic.CreationTime.QuadPart && recent.changed == basic.ChangeTime.QuadPart &&
            recent.written == basic.LastWriteTime.QuadPart && recent.length == size.QuadPart)
            return true;
    }
    if (!verify_image(path, image))
        return false;
    std::lock_guard lock(guard);
    recent = {
        running_pid,   id,       basic.CreationTime.QuadPart, basic.ChangeTime.QuadPart, basic.LastWriteTime.QuadPart,
        size.QuadPart, now + 30s};
    return true;
}

// Hold every path component against replacement through verification and the Windows Installer call.
// Only the OS installer processes the signed cabinet. The desktop image never runs elevated.
class VerifiedFile {
    std::vector<handle> locks;

public:
    bool open(const std::wstring &path, bool package, DWORD running_pid = 0) {
        if (path.size() < 4 || path[1] != ':' || path[2] != '\\' ||
            GetDriveTypeW(path.substr(0, 3).c_str()) != DRIVE_FIXED)
            return false;
        for (auto end = path.find(L'\\', 3);; end = path.find(L'\\', end + 1)) {
            const bool last = end == std::wstring::npos;
            handle file(CreateFileW(path.substr(0, end).c_str(), last ? GENERIC_READ : FILE_READ_ATTRIBUTES,
                                    last ? FILE_SHARE_READ : FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            BY_HANDLE_FILE_INFORMATION info{};
            if (file.get() == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(file.get(), &info) ||
                (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
                bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == last)
                return false;
            locks.push_back(std::move(file));
            if (last)
                break;
        }
        const auto image = locks.back().get();
        if (!package)
            return trusted_image(path, image, running_pid);
        if (!matches_digest(image, QByteArray(package_hash).toLower()))
            return false;
#ifdef FORADECK_LOCAL_SERVICE
        return local_signature();
#else
        return authentic(path, image);
#endif
    }
};

std::wstring installer_path() {
    return QDir::toNativeSeparators(QCoreApplication::applicationDirPath() + "/Fora.Service.msi").toStdWString();
}

std::wstring package_property(MSIHANDLE database, const wchar_t *field) {
    const auto sql = std::wstring(L"SELECT `Value` FROM `Property` WHERE `Property`='") + field + L"'";
    PMSIHANDLE view;
    PMSIHANDLE record;
    wchar_t result[128]{};
    DWORD size = std::size(result);
    if (MsiDatabaseOpenViewW(database, sql.c_str(), &view) != ERROR_SUCCESS ||
        MsiViewExecute(view, 0) != ERROR_SUCCESS || MsiViewFetch(view, &record) != ERROR_SUCCESS ||
        MsiRecordGetStringW(record, 1, result, &size) != ERROR_SUCCESS)
        return {};
    return result;
}

std::wstring trusted_package_id(VerifiedFile &package) {
    if (!*package_hash)
        return {};
    const auto path = installer_path();
    if (!package.open(path, true))
        return {};
    PMSIHANDLE database;
    if (MsiOpenDatabaseW(path.c_str(), nullptr, &database) != ERROR_SUCCESS ||
        package_property(database, L"ProductName") != L"Fora.Service" ||
        package_property(database, L"Manufacturer") != L"ForaSource" ||
        package_property(database, L"UpgradeCode") != upgrade_code || package_property(database, L"ALLUSERS") != L"1" ||
        package_property(database, L"ProductVersion") != QStringLiteral(FORADECK_SERVICE_VERSION).toStdWString())
        return {};
    return package_property(database, L"ProductCode");
}

struct registration {
    std::wstring product;
    QVersionNumber version;
};

registration registered_product() {
    wchar_t code[39]{};
    for (DWORD i = 0; i < 16 && MsiEnumRelatedProductsW(upgrade_code, 0, i, code) == ERROR_SUCCESS; ++i) {
        const auto property = [code](const wchar_t *key) {
            wchar_t value[128]{};
            DWORD count = std::size(value);
            return MsiGetProductInfoExW(code, nullptr, MSIINSTALLCONTEXT_MACHINE, key, value, &count) == ERROR_SUCCESS
                       ? QString::fromWCharArray(value)
                       : QString{};
        };
        if (property(L"InstalledProductName") == "Fora.Service" && property(L"Publisher") == "ForaSource")
            return {code, QVersionNumber::fromString(property(L"VersionString"))};
    }
    return {};
}

bool query(SC_HANDLE service, SERVICE_STATUS_PROCESS &process) {
    DWORD bytes = 0;
    return QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE *>(&process), sizeof(process),
                                &bytes) != FALSE;
}

bool trusted_configuration(SC_HANDLE service, bool polling) {
    alignas(QUERY_SERVICE_CONFIGW) std::array<std::uint8_t, 8192> data{};
    auto *config = reinterpret_cast<QUERY_SERVICE_CONFIGW *>(data.data());
    DWORD needed = 0;
    if (!QueryServiceConfigW(service, config, static_cast<DWORD>(data.size()), &needed) ||
        config->dwServiceType != SERVICE_WIN32_OWN_PROCESS || config->dwStartType != SERVICE_DEMAND_START ||
        !config->lpBinaryPathName || !config->lpServiceStartName ||
        _wcsicmp(config->lpServiceStartName, L"LocalSystem") != 0)
        return false;
    ServiceLocation location;
    if (!location.check(action::update))
        return false;
    const auto image = program_files() + L"\\Fora.Service\\Fora.Service.exe";
    const auto command = L"\"" + image + L"\"";
    if (_wcsicmp(config->lpBinaryPathName, command.c_str()) != 0 &&
        (image.contains(L' ') || _wcsicmp(config->lpBinaryPathName, image.c_str()) != 0))
        return false;
    VerifiedFile binary;
    SERVICE_STATUS_PROCESS process{};
    const auto running = polling && query(service, process) && process.dwCurrentState == SERVICE_RUNNING;
    return binary.open(image, false, running ? process.dwProcessId : 0);
}

service_handle locate(bool start, state &result, bool polling = false) {
    result = state::unavailable;
    const service_handle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT), CloseServiceHandle);
    if (!manager)
        return {nullptr, CloseServiceHandle};
    service_handle service(OpenServiceW(manager.get(), service_name,
                                        SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG | (start ? SERVICE_START : 0)),
                           CloseServiceHandle);
    if (!service && GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST)
        result = state::absent;
    if (!service || !trusted_configuration(service.get(), polling))
        return {nullptr, CloseServiceHandle};
    return service;
}

bool verified_server(HANDLE pipe, SC_HANDLE service) {
    ULONG pid = 0;
    SERVICE_STATUS_PROCESS current{};
    if (!GetNamedPipeServerProcessId(pipe, &pid) || !pid || !query(service, current) ||
        current.dwCurrentState != SERVICE_RUNNING || current.dwProcessId != pid)
        return false;
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr, nullptr,
                        &descriptor) != ERROR_SUCCESS)
        return false;
    const auto release = qScopeGuard([&] { LocalFree(descriptor); });
    return owner && IsWellKnownSid(owner, WinLocalSystemSid);
}

handle open_channel(SC_HANDLE service, bool start, const cancellation &stop, state &result) {
    SERVICE_STATUS_PROCESS process{};
    if (!query(service, process))
        return {};
    if (process.dwCurrentState == SERVICE_STOPPED) {
        if (!start) {
            result = state::stopped;
            return {};
        }
        if (!StartServiceW(service, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)
            return {};
    }
    const auto until = clock_type::now() + 3s;
    while ((!stop || !stop()) && clock_type::now() < until) {
        if (!query(service, process) || process.dwCurrentState == SERVICE_STOPPED ||
            process.dwCurrentState == SERVICE_STOP_PENDING)
            break;
        if (process.dwCurrentState == SERVICE_RUNNING) {
            handle pipe(CreateFileW(name, client_access, 0, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IMPERSONATION, nullptr));
            if (pipe.get() != INVALID_HANDLE_VALUE) {
                if (!verified_server(pipe.get(), service))
                    return {};
                return pipe;
            }
            const auto error = GetLastError();
            if (error == ERROR_ACCESS_DENIED)
                result = state::access_denied;
            if (error != ERROR_PIPE_BUSY)
                break;
        }
        Sleep(50);
    }
    return {};
}

outcome apply(action operation) {
    ServiceLocation location;
    if (!location.check(operation))
        return outcome::failed;
    UINT status_code = ERROR_INSTALL_FAILURE;
    if (operation == action::remove) {
        const auto installed = registered_product();
        if (installed.product.empty())
            return outcome::failed;
        status_code = MsiConfigureProductExW(installed.product.c_str(), INSTALLLEVEL_DEFAULT, INSTALLSTATE_ABSENT,
                                             L"REBOOT=ReallySuppress");
    } else {
        VerifiedFile package;
        if (trusted_package_id(package).empty())
            return outcome::failed;
        status_code = MsiInstallProductW(installer_path().c_str(), L"REBOOT=ReallySuppress");
    }
    if (operation == action::remove && status_code == ERROR_SUCCESS) {
        // Another client may still hold its short-lived SCM query handle.
        // Wait only for deletion already in progress, never repeat the installer request.
        const service_handle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT), CloseServiceHandle);
        for (int i = 0; manager && i < 20; ++i) {
            const service_handle service(OpenServiceW(manager.get(), service_name, SERVICE_QUERY_STATUS),
                                         CloseServiceHandle);
            if (service || GetLastError() != ERROR_SERVICE_MARKED_FOR_DELETE)
                break;
            Sleep(100);
        }
    }
    if (status_code == ERROR_SUCCESS_REBOOT_REQUIRED || status_code == ERROR_SUCCESS_REBOOT_INITIATED)
        return outcome::restart_required;
    if (status_code == ERROR_INSTALL_USEREXIT || status_code == ERROR_CANCELLED)
        return outcome::cancelled;
    return status_code == ERROR_SUCCESS ? outcome::success : outcome::failed;
}
}

service_pipe::handle service_pipe::connect_service(bool start, const cancellation &stop) {
    if (!metadata_service::enabled() || (stop && stop()))
        return {};
    state result;
    const auto service = locate(start, result, true);
    if (!service)
        return {};
    return open_channel(service.get(), start, stop, result);
}

void metadata_service::enable_client() {
    opted_in.store(true);
}

bool metadata_service::enabled() {
    return opted_in.load();
}

metadata_service::availability metadata_service::inspect(bool start) {
    availability result;
    if (!enabled())
        return result;
    VerifiedFile package;
    const auto product = trusted_package_id(package);
    // A damaged or stopped service can still be registered with Windows Installer.
    const auto installed = registered_product();
    const auto expected = QVersionNumber::fromString(FORADECK_SERVICE_VERSION);
    result.compare_products(installed.product, product, installed.version == expected);
    result.newer_package = result.managed && !installed.version.isNull() && installed.version < expected;
#ifdef FORADECK_LOCAL_SERVICE
    result.local_build = true;
#endif
    result.package_expected = *package_hash != '\0';
    result.package_unverified = !result.verified_package && result.package_expected &&
                                QFileInfo::exists(QString::fromStdWString(installer_path()));
    const auto service = locate(start, result.current);
    if (!service) {
        if (result.managed)
            result.current = state::unavailable;
        if (result.current == state::absent && result.verified_package) {
            ServiceLocation location;
            if (!location.check(action::install))
                result.current = state::unavailable;
        }
        return result;
    }
    const auto pipe = open_channel(service.get(), start, {}, result.current);
    if (!pipe)
        return result;
    Connection channel(pipe.get(), {}, 3s);
    Writer request;
    request.header(static_cast<std::uint32_t>(operation::hello));
    bytes reply;
    if (channel.send(request.buffer()) && channel.read(reply))
        result.current = handshake(reply);
    return result;
}

metadata_service::result metadata_service::change(action operation) {
    return manage(operation, inspect, apply);
}
