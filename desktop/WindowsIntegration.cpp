#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <dwmapi.h>
#include <io.h>
#include <memory>
#include <QApplication>
#include <QBuffer>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDesktopServices>
#include <QDialog>
#include <QDirIterator>
#include <QEvent>
#include <QFileInfo>
#include <QIcon>
#include <QMimeDatabase>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSettings>
#include <QStandardPaths>
#include <QTransform>
#include <QUrl>
#include <QWidget>
#include <shlobj.h>
#include <shlwapi.h>
#include <stdexcept>
#include <vector>

#include "ApplicationPaths.h"
#include "Heartbeat.h"
#include "localization.h"
#include "PlatformIntegration.h"
#include "WindowManager.h"
#include "Windows/RegistryScan.h"

namespace {

struct window_search {
    QString path;
    HWND window = nullptr;
};

BOOL CALLBACK find_window(const HWND window, const LPARAM parameter) {
    if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER) || GetWindowTextLengthW(window) == 0) {
        return TRUE;
    }
    DWORD process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    auto &search = *reinterpret_cast<window_search *>(parameter);
    if (foradeck::windows_process_path(process_id).compare(search.path, Qt::CaseInsensitive) == 0) {
        search.window = window;
        return FALSE;
    }
    return TRUE;
}

void apply_native_frame(QWidget *const window, const bool dark, const bool glass) {
    if (!window->isWindow() || (window->windowFlags() & Qt::FramelessWindowHint) || !window->internalWinId() ||
        QGuiApplication::platformName() != "windows")
        return;
    const auto handle = reinterpret_cast<HWND>(window->internalWinId());
    // Windows 11 attributes are numeric for compatibility with older MinGW headers.
    constexpr DWORD immersive_dark_mode_attribute = 20;
    constexpr DWORD corner_preference_attribute = 33;
    constexpr DWORD border_color_attribute = 34;
    constexpr DWORD caption_color_attribute = 35;
    constexpr DWORD text_color_attribute = 36;
    const BOOL dark_value = dark;
    DwmSetWindowAttribute(handle, immersive_dark_mode_attribute, &dark_value, sizeof(dark_value));
    const auto palette = window->palette();
    const auto native_color = [](const QColor &color) { return RGB(color.red(), color.green(), color.blue()); };
    const auto surface_role = qobject_cast<QDialog *>(window) ? QPalette::Base : QPalette::Window;
    const auto plugin_caption = window->property("foradeckPluginCaptionColor").value<QColor>();
    const COLORREF caption_color =
        native_color(plugin_caption.isValid() ? plugin_caption : palette.color(surface_role));
    const COLORREF text_color = native_color(palette.color(QPalette::WindowText));
    // Older Windows versions retain their native frame when an attribute is unsupported.
    DwmSetWindowAttribute(handle, caption_color_attribute, &caption_color, sizeof(caption_color));
    DwmSetWindowAttribute(handle, text_color_attribute, &text_color, sizeof(text_color));
    DwmSetWindowAttribute(handle, border_color_attribute, &caption_color, sizeof(caption_color));
    const int round_corners = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(handle, corner_preference_attribute, &round_corners, sizeof(round_corners));
    const int backdrop = glass ? 2 : 1;
    DwmSetWindowAttribute(handle, 38, &backdrop, sizeof(backdrop));
}

class WindowAppearanceFilter final : public QObject {
    bool dark = false;
    bool glass = false;

public:
    using QObject::QObject;

    void refresh(const bool dark_value, const bool glass_value) {
        dark = dark_value;
        glass = glass_value;
        for (auto *window : QApplication::topLevelWidgets())
            if (window->isVisible())
                apply(window);
    }

    void apply(QWidget *const window) const { apply_native_frame(window, dark, glass); }

protected:
    bool eventFilter(QObject *const object, QEvent *const event) override {
        const bool plugin_caption_changed =
            event->type() == QEvent::DynamicPropertyChange &&
            static_cast<const QDynamicPropertyChangeEvent *>(event)->propertyName() == "foradeckPluginCaptionColor";
        if (event->type() == QEvent::Show || event->type() == QEvent::WinIdChange ||
            event->type() == QEvent::PaletteChange || plugin_caption_changed) {
            if (auto *window = qobject_cast<QWidget *>(object); window && window->isWindow())
                apply(window);
        }
        return QObject::eventFilter(object, event);
    }
};

}

QString desktop_platform::default_global_shortcut() {
    return "Ctrl+Alt+Shift+Space";
}

QString desktop_platform::default_overlay_shortcut() {
    return "Ctrl+Alt+Space";
}

void desktop_platform::activate_overlay(QWidget *const window) {
    window->raise();
    window->activateWindow();
}

bool desktop_platform::window_activation_supported() {
    return true;
}

bool WindowManager::activate_window(const app_record &record) {
    window_search search{QDir::toNativeSeparators(Application::process_path(record)), nullptr};
    if (search.path.isEmpty())
        return false;
    EnumWindows(find_window, reinterpret_cast<LPARAM>(&search));
    if (!search.window) {
        return false;
    }
    if (IsIconic(search.window)) {
        ShowWindowAsync(search.window, SW_RESTORE);
    }
    if (!SetForegroundWindow(search.window)) {
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck",
                                        "Windows could not switch windows. Select the application on the taskbar.")
                .toStdString());
    }
    return true;
}

void desktop_platform::open_folder(const QString &path) {
    const foradeck::ComScope com;
    const auto directory = QDir::toNativeSeparators(QFileInfo(path).absolutePath()).toStdWString();
    const auto result = reinterpret_cast<INT_PTR>(
        ShellExecuteW(nullptr, L"explore", directory.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    if (result <= 32)
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "Could not open the application folder.").toStdString());
}

bool desktop_platform::reveal_file(const QString &path) {
    const foradeck::ComScope com;
    const auto target = QDir::toNativeSeparators(path).toStdWString();
    if (auto *item = ILCreateFromPathW(target.c_str())) {
        const auto release = qScopeGuard([&] { ILFree(item); });
        if (SUCCEEDED(SHOpenFolderAndSelectItems(item, 0, nullptr, 0)))
            return true;
    }
    const auto folder = QDir::toNativeSeparators(QFileInfo(path).absolutePath()).toStdWString();
    return reinterpret_cast<INT_PTR>(
               ShellExecuteW(nullptr, L"explore", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}

bool desktop_platform::open_url(const QUrl &url) {
    return QDesktopServices::openUrl(url);
}

namespace {
QByteArray shortcut_icon_data(const QIcon &icon) {
    if (icon.isNull()) {
        QFile original(":/assets/foradeck.ico");
        return original.open(QIODevice::ReadOnly) ? original.readAll() : QByteArray{};
    }

    constexpr quint8 sizes[]{16, 20, 24, 32, 48, 64, 128, 0}; // An ICO dimension of zero encodes 256 pixels.
    QByteArray contents;
    QByteArray frames;
    QDataStream header(&contents, QIODevice::WriteOnly);
    header.setByteOrder(QDataStream::LittleEndian);
    header << quint16{0} << quint16{1} << quint16{std::size(sizes)};
    quint32 offset = 6 + 16 * std::size(sizes);
    for (const auto dimension : sizes) {
        const int size = dimension == 0 ? 256 : dimension;
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        if (!icon.pixmap(QSize(size, size), 1.0).save(&buffer, "PNG"))
            return {};
        const auto length = static_cast<quint32>(png.size());
        header << dimension << dimension << quint8{0} << quint8{0} << quint16{1} << quint16{32} << length << offset;
        frames.append(png);
        offset += length;
    }
    contents.append(frames);
    return contents;
}
}

void desktop_platform::update_shortcut_icon(const QIcon &icon) {
    const auto path = QDir(QCoreApplication::applicationDirPath()).filePath("foradeck-shortcut.ico");
    const QFileInfo target(path);
    if (QGuiApplication::platformName() != "windows" || target.isSymLink() ||
        (!target.isFile() && !installed_for_updates()))
        return;
    const auto contents = shortcut_icon_data(icon);
    if (contents.isEmpty())
        return;
    QFile current(path);
    if (current.open(QIODevice::ReadOnly) && current.size() == contents.size() && current.readAll() == contents)
        return;
    current.close();
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(contents) != contents.size() || !file.commit()) {
        qWarning() << "Could not refresh the Fora.Deck shortcut icon:" << file.errorString();
        return;
    }
    const auto desktop = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    const auto programs = QStandardPaths::writableLocation(QStandardPaths::ApplicationsLocation);
    for (const auto &shortcut : {desktop + "/Fora.Deck.lnk", programs + "/Fora.Deck/Fora.Deck.lnk"}) {
        if (QFileInfo::exists(shortcut)) {
            const auto native_path = QDir::toNativeSeparators(shortcut).toStdWString();
            SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, native_path.c_str(), nullptr);
        }
    }
}

bool desktop_platform::installed_for_updates() {
    if (application_paths::portable_mode())
        return false;
    const QSettings uninstall("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
                              "{2B7F5CF1-ABF4-4992-899D-B0A17F8DA51E}_is1",
                              QSettings::Registry64Format);
    const auto installed_path = QFileInfo(uninstall.value("InstallLocation").toString()).canonicalFilePath();
    const auto current_path = QFileInfo(QCoreApplication::applicationDirPath()).canonicalFilePath();
    return !installed_path.isEmpty() && !current_path.isEmpty() &&
           installed_path.compare(current_path, Qt::CaseInsensitive) == 0;
}

namespace {
using update_handle = std::unique_ptr<void, decltype(&CloseHandle)>;

update_handle open_update_path(const QString &path, DWORD access, DWORD sharing, bool directory) {
    const auto flags = FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0);
    auto handle = CreateFileW(QDir::toNativeSeparators(path).toStdWString().c_str(), access, sharing, nullptr,
                              OPEN_EXISTING, flags, nullptr);
    update_handle result(handle == INVALID_HANDLE_VALUE ? nullptr : handle, CloseHandle);
    BY_HANDLE_FILE_INFORMATION info{};
    if (result &&
        (!GetFileInformationByHandle(result.get(), &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
         bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory)) {
        result.reset();
        SetLastError(ERROR_INVALID_DATA);
    }
    return result;
}

QByteArray update_object(HANDLE handle, bool directory) {
    FILE_ID_INFO id{};
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandleEx(handle, FileIdInfo, &id, sizeof(id)) ||
        !GetFileInformationByHandle(handle, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory ||
        (!info.nFileIndexLow && !info.nFileIndexHigh) || (!directory && info.nNumberOfLinks != 1))
        return {};
    return QByteArray(reinterpret_cast<const char *>(&id), sizeof(id)) +
           QByteArray(reinterpret_cast<const char *>(&info.ftCreationTime), sizeof(FILETIME));
}

QByteArray update_identity(HANDLE folder, HANDLE file) {
    const auto parent = update_object(folder, true);
    const auto child = update_object(file, false);
    if (parent.isEmpty() || child.isEmpty())
        return {};
    // Keep the original combined stamp first. The second stamp lets a later run verify an empty folder.
    return QCryptographicHash::hash(parent + child, QCryptographicHash::Sha256) +
           QCryptographicHash::hash(parent, QCryptographicHash::Sha256);
}
}

QByteArray desktop_platform::update_installer_identity(QFile &installer) {
    const auto folder = open_update_path(QFileInfo(installer).absolutePath(), FILE_READ_ATTRIBUTES,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE, true);
    if (!folder || installer.handle() < 0)
        return {};
    return update_identity(folder.get(), reinterpret_cast<HANDLE>(_get_osfhandle(installer.handle())));
}

bool desktop_platform::remove_update_installer(const QString &path, const QByteArray &identity,
                                               const QByteArray &digest) {
    const auto parts = path.split('/');
    const auto folder_info = QFileInfo(path).dir();
    if ((identity.size() != 32 && identity.size() != 64) || digest.size() != 32 || parts.size() < 3 ||
        parts.front().size() != 2 || !parts.front().endsWith(':') || parts.back() != "Fora.Deck-setup.exe" ||
        !folder_info.dirName().startsWith("foradeck-update-") ||
        QFileInfo(folder_info.absolutePath()).absolutePath().compare(QDir::tempPath(), Qt::CaseInsensitive))
        return false;
    auto current = parts.front() + '/';
    if (GetDriveTypeW(QDir::toNativeSeparators(current).toStdWString().c_str()) != DRIVE_FIXED)
        return false;
    // Pin each ancestor against renames. Never follow a junction, even if it points to the original folder.
    std::vector<update_handle> parents;
    for (qsizetype i = 1; i < parts.size() - 1; ++i) {
        const auto &part = parts[i];
        if (part.isEmpty() || part == "." || part == ".." || part.contains(':') || part.contains('\\'))
            return false;
        current += part;
        const bool last = i == parts.size() - 2;
        auto parent = open_update_path(current, FILE_READ_ATTRIBUTES | (last ? DELETE : 0),
                                       FILE_SHARE_READ | FILE_SHARE_WRITE, true);
        if (!parent)
            return GetLastError() == ERROR_PATH_NOT_FOUND || GetLastError() == ERROR_FILE_NOT_FOUND;
        parents.push_back(std::move(parent));
        current += '/';
    }
    const auto folder = parents.back().get();
    FILE_DISPOSITION_INFO disposition{TRUE};
    const auto remove_folder = [&] {
        // Windows only accepts a directory disposition when the directory is empty.
        return SetFileInformationByHandle(folder, FileDispositionInfo, &disposition, sizeof(disposition)) != FALSE;
    };
    auto file = open_update_path(path, GENERIC_READ | DELETE, 0, false);
    if (!file) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND)
            return false;
        if (identity.size() == 32)
            return true; // An old receipt alone cannot establish ownership of an empty directory.
        const auto parent = update_object(folder, true);
        return !parent.isEmpty() && QCryptographicHash::hash(parent, QCryptographicHash::Sha256) == identity.last(32) &&
               remove_folder();
    }
    const auto matches = [&] { return update_identity(folder, file.get()).left(identity.size()) == identity; };
    LARGE_INTEGER size{};
    if (!matches() || !GetFileSizeEx(file.get(), &size) || size.QuadPart <= 0 || size.QuadPart > 512LL * 1024 * 1024)
        return false;
    {
        QDirIterator entries(current, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        if (!entries.hasNext() || entries.next() != path || entries.hasNext())
            return false;
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray chunk(64 * 1024, Qt::Uninitialized);
    DWORD read = 0;
    do {
        if (!ReadFile(file.get(), chunk.data(), static_cast<DWORD>(chunk.size()), &read, nullptr))
            return false;
        hash.addData(QByteArrayView(chunk).first(read));
    } while (read);
    if (hash.result() != digest || !matches())
        return false;
    // A mapped or locked installer must stay in the queue. Delete only via the very handles we checked.
    if (!SetFileInformationByHandle(file.get(), FileDispositionInfo, &disposition, sizeof(disposition)))
        return false;
    file.reset();
    return remove_folder();
}

bool desktop_platform::start_update_installer(const QString &path, QString &error) {
    if (!installed_for_updates()) {
        error = QCoreApplication::translate("Fora.Deck", "This copy of Fora.Deck was not installed by the installer.");
        return false;
    }
    const auto native_path = QDir::toNativeSeparators(path).toStdWString();
    const auto parameters =
        ("/SP- /NORESTART /DIR=\"" + QDir::toNativeSeparators(QCoreApplication::applicationDirPath()) + '"')
            .toStdWString();
    SHELLEXECUTEINFOW execution{};
    execution.cbSize = sizeof(execution);
    execution.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    execution.lpVerb = L"open";
    execution.lpFile = native_path.c_str();
    execution.lpParameters = parameters.c_str();
    execution.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&execution)) {
        error = QCoreApplication::translate("Fora.Deck", "Could not start the installer (Windows error %1).")
                    .arg(GetLastError());
        return false;
    }
    if (execution.hProcess)
        CloseHandle(execution.hProcess);
    return true;
}

desktop_platform::file_association desktop_platform::default_file_application(const QString &path) {
    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const auto cleanup_com = qScopeGuard([initialized] {
        if (SUCCEEDED(initialized))
            CoUninitialize();
    });
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE)
        return {};
    const auto suffix = QFileInfo(path).suffix();
    if (suffix.isEmpty())
        return {};
    const auto association = ('.' + suffix).toStdWString();
    const auto query = [&](const ASSOCSTR kind) {
        DWORD length = 0;
        AssocQueryStringW(ASSOCF_NONE, kind, association.c_str(), L"open", nullptr, &length);
        if (!length || length > 32768)
            return QString{};
        std::vector<wchar_t> buffer(length);
        return SUCCEEDED(AssocQueryStringW(ASSOCF_NONE, kind, association.c_str(), L"open", buffer.data(), &length))
                   ? QString::fromWCharArray(buffer.data())
                   : QString{};
    };
    file_association result;
    result.name = query(ASSOCSTR_FRIENDLYAPPNAME);
    const auto executable = query(ASSOCSTR_EXECUTABLE);
    if (result.name.isEmpty() && !executable.isEmpty())
        result.name = QFileInfo(executable).completeBaseName();
    if (!executable.isEmpty()) {
        HICON icon = nullptr;
        const auto cleanup_icon = qScopeGuard([&icon] {
            if (icon)
                DestroyIcon(icon);
        });
        ExtractIconExW(executable.toStdWString().c_str(), 0, &icon, nullptr, 1);
        if (icon)
            result.icon = QImage::fromHICON(icon);
    }
    return result;
}

QImage desktop_platform::application_icon(const QString &path) {
    const auto resource_icon = [](LPCWSTR file) {
        HICON icon = nullptr;
        const auto cleanup = qScopeGuard([&icon] {
            if (icon)
                DestroyIcon(icon);
        });
        // ExtractIconEx chooses the system large-icon size, often just 32 px. Request the full resource
        // and downsample on this worker to keep the catalog and process icon caches bounded.
        SHDefExtractIconW(file, 0, 0, &icon, nullptr, 256);
        if (!icon)
            ExtractIconExW(file, 0, &icon, nullptr, 1);
        auto image = icon ? QImage::fromHICON(icon) : QImage{};
        if (image.width() > 128 || image.height() > 128)
            image = image.scaled(128, 128, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        return image;
    };
    const auto native_path = QDir::toNativeSeparators(path).toStdWString();
    if (auto image = resource_icon(native_path.c_str()); !image.isNull())
        return image;
    // Shell providers and file associations are resolved on LibraryModel's icon worker.
    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const auto cleanup_com = qScopeGuard([initialized] {
        if (SUCCEEDED(initialized))
            CoUninitialize();
    });
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE)
        return {};
    if (QMimeDatabase{}.mimeTypeForFile(path, QMimeDatabase::MatchExtension).name().startsWith("image/")) {
        IShellItemImageFactory *raw_factory = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(native_path.c_str(), nullptr, IID_PPV_ARGS(&raw_factory)))) {
            const auto release_factory = [](IShellItemImageFactory *factory) { factory->Release(); };
            const std::unique_ptr<IShellItemImageFactory, decltype(release_factory)> factory(raw_factory,
                                                                                             release_factory);
            HBITMAP bitmap = nullptr;
            const auto cleanup_bitmap = qScopeGuard([&bitmap] {
                if (bitmap)
                    DeleteObject(bitmap);
            });
            if (SUCCEEDED(factory->GetImage({128, 128}, SIIGBF_THUMBNAILONLY, &bitmap)) && bitmap) {
                const auto image = QImage::fromHBITMAP(bitmap);
                if (!image.isNull())
                    return image;
            }
        }
    }
    DWORD length = 0;
    const auto association = ('.' + QFileInfo(path).suffix()).toStdWString();
    AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_EXECUTABLE, association.c_str(), L"open", nullptr, &length);
    if (length > 0 && length <= 32768) {
        std::vector<wchar_t> executable(length);
        if (SUCCEEDED(AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_EXECUTABLE, association.c_str(), L"open",
                                        executable.data(), &length))) {
            if (auto image = resource_icon(executable.data()); !image.isNull())
                return image;
        }
    }
    // Packaged applications may not expose an executable; their Shell file icon still follows the association.
    SHFILEINFOW info{};
    const auto cleanup_icon = qScopeGuard([&info] {
        if (info.hIcon)
            DestroyIcon(info.hIcon);
    });
    if (SHGetFileInfoW(native_path.c_str(), 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON) && info.hIcon)
        return QImage::fromHICON(info.hIcon);
    return {};
}

bool desktop_platform::set_autostart(const bool enabled, QString &error) {
    QSettings startup("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run", QSettings::NativeFormat);
    if (enabled) {
        startup.setValue("Fora.Deck",
                         '"' + QDir::toNativeSeparators(QApplication::applicationFilePath()) + "\" --background");
    } else {
        startup.remove("Fora.Deck");
    }
    startup.sync();
    if (startup.status() != QSettings::NoError) {
        error = QCoreApplication::translate("Fora.Deck", "Could not change autostart in the Windows registry.");
        return false;
    }
    startup.remove("XLibrary");
    startup.sync();
    if (startup.status() != QSettings::NoError) {
        error = QCoreApplication::translate("Fora.Deck", "Could not change autostart in the Windows registry.");
        return false;
    }
    return true;
}

bool desktop_platform::translucent_windows_supported() {
    // DWM compositing is always enabled on the supported Windows 10+ versions.
    return true;
}

QImage desktop_platform::search_backdrop(QWidget *window, const QRect &area) {
    // The DWM material covers a layered HWND's rectangular margins, including transparent pixels.
    // Instead, downsample directly into a small color grid before the launcher becomes visible.
    if (!window || window->isVisible() || !window->internalWinId() || QGuiApplication::platformName() != "windows")
        return {};
    HIGHCONTRASTW contrast{sizeof(HIGHCONTRASTW), 0, nullptr};
    BOOL reduced_transparency = FALSE;
    if (GetSystemMetrics(SM_REMOTESESSION) ||
        !SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) ||
        (contrast.dwFlags & HCF_HIGHCONTRASTON) ||
        !SystemParametersInfoW(SPI_GETDISABLEOVERLAPPEDCONTENT, 0, &reduced_transparency, 0) || reduced_transparency)
        return {};

    const auto panel = area.intersected(window->rect());
    if (panel.width() < 64 || panel.height() < 32)
        return {};
    const auto scale = window->devicePixelRatioF();
    const auto bounds = QTransform::fromScale(scale, scale).mapRect(panel);
    POINT origin{bounds.x(), bounds.y()};
    if (!ClientToScreen(reinterpret_cast<HWND>(window->internalWinId()), &origin))
        return {};
    // Never allocate a screen-resolution surface. Each cell represents at least 16 logical pixels.
    const int columns = qMin(40, panel.width() / 16);
    const int rows = qMin(40, panel.height() / 16);
    const auto screen_dc = GetDC(nullptr);
    if (!screen_dc)
        return {};
    const auto release_screen = qScopeGuard([&] { ReleaseDC(nullptr, screen_dc); });
    const auto target = CreateCompatibleDC(screen_dc);
    if (!target)
        return {};
    const auto release_target = qScopeGuard([&] { DeleteDC(target); });
    const auto bitmap = CreateCompatibleBitmap(screen_dc, columns, rows);
    if (!bitmap)
        return {};
    const auto release_bitmap = qScopeGuard([&] { DeleteObject(bitmap); });
    const auto previous = SelectObject(target, bitmap);
    if (!previous || previous == HGDI_ERROR)
        return {};
    auto restore = qScopeGuard([&] { SelectObject(target, previous); });
    if (!SetStretchBltMode(target, HALFTONE) || !SetBrushOrgEx(target, 0, 0, nullptr) ||
        !StretchBlt(target, 0, 0, columns, rows, screen_dc, origin.x, origin.y, bounds.width(), bounds.height(),
                    SRCCOPY))
        return {};
    SelectObject(target, previous);
    restore.dismiss();
    auto grid = QImage::fromHBITMAP(bitmap);
    if (grid.isNull())
        return {};
    return grid.convertToFormat(QImage::Format_RGB32);
}

bool desktop_platform::idle_for_indexing() {
    LASTINPUTINFO input{sizeof(LASTINPUTINFO), 0};
    return GetLastInputInfo(&input) && GetTickCount() - input.dwTime >= 5UL * 60 * 1000;
}

bool desktop_platform::animations_enabled() {
    if (qApp->property("foradeck_disable_animations").toBool())
        return false;
    BOOL enabled = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
    return enabled;
}

void desktop_platform::apply_backdrop(QWidget *const window, const bool dark, const bool glass) {
    static auto *const filter = [] {
        auto *result = new WindowAppearanceFilter(qApp);
        qApp->installEventFilter(result);
        return result;
    }();
    filter->refresh(dark, glass);
    window->winId();
    filter->apply(window);
}

GlobalHotkey::GlobalHotkey(QString, QObject *const parent) : QObject(parent) {
    qApp->installNativeEventFilter(this);
}

GlobalHotkey::~GlobalHotkey() {
    qApp->removeNativeEventFilter(this);
    if (current_id) {
        UnregisterHotKey(nullptr, current_id);
    }
}

bool GlobalHotkey::set_sequence(const QKeySequence &value, QString &error) {
    refused_sequence = {};
    if (sequence == value) {
        return true;
    }
    if (value.isEmpty()) {
        if (current_id) {
            UnregisterHotKey(nullptr, current_id);
        }
        current_id = 0;
        sequence = value;
        return true;
    }
    if (value.count() != 1) {
        error = QCoreApplication::translate("Fora.Deck", "Use a single key combination.");
        return false;
    }
    const auto combination = value[0];
    const auto key = combination.key();
    UINT virtual_key = 0;
    if (key >= Qt::Key_A && key <= Qt::Key_Z) {
        virtual_key = static_cast<UINT>(key);
    } else if (key >= Qt::Key_0 && key <= Qt::Key_9) {
        virtual_key = static_cast<UINT>(key);
    } else if (key >= Qt::Key_F1 && key <= Qt::Key_F24) {
        virtual_key = VK_F1 + key - Qt::Key_F1;
    } else if (key == Qt::Key_Space) {
        virtual_key = VK_SPACE;
    } else {
        error = QCoreApplication::translate("Fora.Deck", "Use a letter, digit, F1–F24, or Space.");
        return false;
    }
    const auto modifiers = combination.keyboardModifiers();
    if (!(modifiers & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
        error = QCoreApplication::translate("Fora.Deck", "Add Ctrl, Alt, or Win to the global shortcut.");
        return false;
    }
    if (modifiers & ~(Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier | Qt::ShiftModifier)) {
        error = QCoreApplication::translate("Fora.Deck", "The shortcut contains an unsupported modifier.");
        return false;
    }
    UINT flags = MOD_NOREPEAT;
    if (modifiers & Qt::ControlModifier)
        flags |= MOD_CONTROL;
    if (modifiers & Qt::AltModifier)
        flags |= MOD_ALT;
    if (modifiers & Qt::ShiftModifier)
        flags |= MOD_SHIFT;
    if (modifiers & Qt::MetaModifier)
        flags |= MOD_WIN;
    if (next_id > 0xbfff) {
        error = QCoreApplication::translate("Fora.Deck", "Restart Fora.Deck before changing the shortcut again.");
        return false;
    }
    if (!RegisterHotKey(nullptr, next_id, flags, virtual_key)) {
        refused_sequence = value;
        error = QCoreApplication::translate("Fora.Deck", "The shortcut is in use by Windows or another application.");
        return false;
    }
    // Never reuse a successful ID: a previous WM_HOTKEY can still be queued after unregistration.
    const auto new_id = next_id++;
    if (current_id) {
        UnregisterHotKey(nullptr, current_id);
    }
    current_id = new_id;
    sequence = value;
    return true;
}

bool GlobalHotkey::nativeEventFilter(const QByteArray &, void *const message, qintptr *const result) {
    const auto *event = static_cast<MSG *>(message);
    if (event->message == WM_HOTKEY && event->wParam == static_cast<WPARAM>(current_id) && current_id) {
        // Qt passes a null result for messages handled by the thread's event loop.
        if (result)
            *result = 0;
        emit activated();
        return true;
    }
    return false;
}

qint64 desktop_platform::launch_application(const app_record &record, const launch_mode mode) {
    if (mode == launch_mode::activate || mode == launch_mode::activate_only) {
        if (WindowManager::activate_window(record))
            return 0;
        if (mode == launch_mode::activate_only)
            throw std::runtime_error(
                QCoreApplication::translate("Workspaces", "The existing window could not be activated.").toStdString());
    }
    return Application::launch_application(record, mode);
}
