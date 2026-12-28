#include <algorithm>
#include <optional>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QtEndian>
#include <tuple>

#include "BrowserImportProtocol.h"
#include "BrowserSession.h"
#include "SqliteHelpers.h"
#include "WorkspaceTypes.h"

namespace {
constexpr qsizetype session_file_limit = 64 * 1024 * 1024;
constexpr qsizetype firefox_json_limit = 128 * 1024 * 1024;

QByteArray read_session_file(const QString &path) {
    if (path.isEmpty())
        return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > session_file_limit)
        return {};
    auto bytes = file.read(file.size());
    return file.error() == QFileDevice::NoError ? bytes : QByteArray{};
}

// Firefox JSONLZ4 stores the decoded size and a raw LZ4 block after its magic.
QByteArray firefox_json(const QByteArrayView bytes) {
    const QByteArrayView magic("mozLz40\0", 8);
    if (!bytes.startsWith(magic) || bytes.size() <= 12)
        return {};
    const auto size = qFromLittleEndian<quint32>(bytes.data() + 8);
    if (size == 0 || size > firefox_json_limit)
        return {};
    QByteArray json(size, Qt::Uninitialized);
    qsizetype input = 12;
    qsizetype written = 0;
    const auto length = [&](qsizetype value) {
        if (value == 15) {
            qsizetype extra;
            do {
                if (input == bytes.size())
                    return qsizetype{-1};
                extra = static_cast<quint8>(bytes[input++]);
                value += extra;
            } while (extra == 255);
        }
        return value;
    };
    while (input < bytes.size()) {
        const auto token = static_cast<quint8>(bytes[input++]);
        const auto literals = length(token >> 4);
        if (literals < 0 || literals > bytes.size() - input || literals > size - written)
            return {};
        std::copy_n(bytes.data() + input, literals, json.data() + written);
        input += literals;
        written += literals;
        if (input == bytes.size())
            return written == size ? json : QByteArray{};
        if (bytes.size() - input < 2)
            return {};
        const auto offset = qFromLittleEndian<quint16>(bytes.data() + input);
        input += 2;
        const auto match = length(token & 15);
        if (offset == 0 || offset > written || match < 0 || match + 4 > size - written)
            return {};
        // LZ4 copies can overlap. Forward copying repeats the previous pattern.
        auto *output = json.data();
        for (qsizetype end = written + match + 4; written < end; ++written)
            output[written] = output[written - offset];
    }
    return {};
}

void append_link(browser_capture_window &window, browser_capture_link link, const bool selected) {
    if (!foradeck::valid_workspace_url(link.url))
        return;
    if (window.links.size() == browser_import::result_limit) {
        window.truncated = true;
        return;
    }
    if (selected)
        window.active_title = link.title.left(512);
    link.title = link.title.left(256);
    window.links.append(std::move(link));
}

void keep_window(QVector<browser_capture_window> &result, browser_capture_window window, bool &limited) {
    if (window.links.isEmpty())
        return;
    if (result.size() < browser_import::window_limit) {
        result.append(std::move(window));
        return;
    }
    limited = true;
    // Inside a single profile the active window is authoritative, even without a tab timestamp.
    const auto preferred = [](const browser_capture_window &left, const browser_capture_window &right) {
        return left.was_active != right.was_active ? left.was_active : foradeck::newer_browser_window(left, right);
    };
    const auto oldest = std::ranges::max_element(result, preferred);
    if (preferred(window, *oldest))
        *oldest = std::move(window);
}

QVector<browser_capture_window> firefox_windows(const QDir &profile, const std::stop_token stop) {
    const auto recovery = profile.filePath("sessionstore-backups/recovery.jsonlz4");
    const auto path = QFileInfo::exists(recovery) ? recovery : profile.filePath("sessionstore.jsonlz4");
    const auto state = QJsonDocument::fromJson(firefox_json(read_session_file(path))).object();
    const auto windows = state.value("windows").toArray();
    const auto saved_at = QFileInfo(path).lastModified().toMSecsSinceEpoch();
    QVector<browser_capture_window> result;
    bool limited = false;
    qsizetype window_index = 0;
    for (const auto &value : windows) {
        ++window_index;
        if (stop.stop_requested())
            return {};
        const auto data = value.toObject();
        if (data.value("isPrivate").toBool() || data.value("isPopup").toBool())
            continue;
        browser_capture_window window{"firefox", {}, {}, {}};
        window.saved_at_ms = saved_at;
        window.was_active = window_index == state.value("selectedWindow").toInt();
        const auto selected = data.value("selected").toInt();
        qsizetype position = 0;
        for (const auto &tab_value : data.value("tabs").toArray()) {
            ++position;
            const auto tab = tab_value.toObject();
            window.last_active_ms = qMax(window.last_active_ms, tab.value("lastAccessed").toInteger());
            const auto current = tab.value("index").toInt();
            const auto entries = tab.value("entries").toArray();
            if (current <= 0 || current > entries.size())
                continue;
            const auto entry = entries.at(current - 1).toObject();
            const auto title = entry.value("title").toString();
            const auto icon = tab.value("image").toString();
            append_link(window,
                        {title, entry.value("url").toString(),
                         icon.size() <= 256 * 1024 ? QUrl(icon, QUrl::StrictMode) : QUrl{}},
                        position == selected);
        }
        keep_window(result, std::move(window), limited);
    }
    if (limited)
        for (auto &window : result)
            window.truncated = true;
    return result;
}

struct chromium_tab {
    qint32 window = 0;
    qint32 position = -1;
    qint32 current = -1;
    qint64 last_active_ms = 0;
    QMap<qint32, browser_capture_link> entries;
};

struct chromium_window {
    qint32 type = -1;
    qint32 selected = -1;
    qint64 last_active_ms = 0;
    QMap<std::pair<qint32, qint32>, browser_capture_link> tabs;
};

qint32 session_int(const QByteArrayView data, const qsizetype offset) {
    return qFromLittleEndian<qint32>(data.data() + offset);
}

std::optional<QByteArrayView> pickle_string(QByteArrayView &pickle, const qsizetype unit) {
    if (pickle.size() < 4)
        return {};
    const auto count = session_int(pickle, 0);
    pickle = pickle.sliced(4);
    if (count < 0 || count > pickle.size() / unit)
        return {};
    const auto bytes = count * unit;
    const auto padded = (bytes + 3) & ~qsizetype{3};
    if (padded > pickle.size())
        return {};
    const auto result = pickle.first(bytes);
    pickle = pickle.sliced(padded);
    return result;
}

bool update_chromium_navigation(QMap<qint32, chromium_tab> &tabs, const QByteArrayView data) {
    if (data.size() < 12 || session_int(data, 0) != data.size() - 4)
        return false;
    const auto tab_id = session_int(data, 4);
    const auto index = session_int(data, 8);
    auto pickle = data.sliced(12);
    const auto url = pickle_string(pickle, 1);
    const auto title = pickle_string(pickle, 2);
    if (!url || !title || index < 0)
        return false;
    QString decoded_title(qMin<qsizetype>(title->size() / 2, 512), Qt::Uninitialized);
    for (qsizetype position = 0; position < decoded_title.size(); ++position)
        decoded_title[position] = QChar(qFromLittleEndian<quint16>(title->data() + position * 2));
    tabs[tab_id].entries.insert(index, {decoded_title, QString::fromUtf8(*url), {}});
    return true;
}

void prune_chromium_navigation(chromium_tab &tab, const qint32 first, const qint32 count) {
    if (first < 0 || count <= 0)
        return;
    const qint64 end = qint64{first} + count;
    QMap<qint32, browser_capture_link> kept;
    for (auto entry = tab.entries.begin(); entry != tab.entries.end(); ++entry) {
        if (entry.key() < first)
            kept.insert(entry.key(), std::move(entry.value()));
        else if (entry.key() >= end)
            kept.insert(entry.key() - count, std::move(entry.value()));
    }
    tab.entries = std::move(kept);
    if (tab.current >= end)
        tab.current -= count;
    else if (tab.current >= first)
        tab.current = first - 1;
}

struct chromium_launch_window {
    QSet<qint32> tabs;
    QVector<QString> urls;
};

struct chromium_launch_state {
    QMap<qint32, chromium_launch_window> windows;
    QSet<qint32> tabs;
    bool valid = false;
};

bool chromium_family(const QString &family) {
    return family == "chrome" || family == "edge" || family == "brave" || family == "opera" || family == "opera-gx";
}

QString latest_chromium_session(const QString &directory) {
    const QDir sessions(QDir(directory).filePath("Sessions"));
    const auto files = sessions.entryList({"Session_*"}, QDir::Files | QDir::NoSymLinks, QDir::Unsorted);
    QString latest;
    qulonglong latest_timestamp = 0;
    for (const auto &file : files) {
        bool numeric = false;
        const auto timestamp = QStringView(file).sliced(8).toULongLong(&numeric);
        if (numeric && timestamp > latest_timestamp) {
            latest = file;
            latest_timestamp = timestamp;
        }
    }
    return latest.isEmpty() ? QString{} : sessions.filePath(latest);
}

QVector<browser_capture_window> chromium_windows(const QByteArrayView bytes, const QString &family,
                                                 chromium_launch_state *launch = nullptr,
                                                 const std::stop_token stop = {}) {
    // Chromium SessionService stores a log of changes, including the current history index of each tab.
    if (bytes.size() < 8 || !bytes.startsWith("SNSS") || session_int(bytes, 4) != 3)
        return {};
    QMap<qint32, chromium_tab> tabs;
    QMap<qint32, chromium_window> windows;
    QSet<qint32> closed_windows;
    qint32 active_window = 0;
    bool initial_state = false;
    bool incomplete = false;
    qsizetype position = 8;
    for (; position + 2 <= bytes.size();) {
        if (stop.stop_requested())
            return {};
        const auto size = qFromLittleEndian<quint16>(bytes.data() + position);
        position += 2;
        if (!size || size > bytes.size() - position) {
            incomplete = true;
            break;
        }
        const auto command = static_cast<quint8>(bytes[position]);
        const auto data = bytes.sliced(position + 1, size - 1);
        position += size;
        if (command == 255) {
            if (data.isEmpty())
                initial_state = true;
            else
                incomplete = true;
            continue;
        }
        const auto id = data.size() >= 4 ? session_int(data, 0) : 0;
        const auto value = data.size() >= 8 ? session_int(data, 4) : 0;
        switch (command) {
        case 0:
            if (data.size() == 8)
                tabs[value].window = id;
            else
                incomplete = true;
            break;
        case 2:
            if (data.size() == 8)
                tabs[id].position = value;
            else
                incomplete = true;
            break;
        case 5:
            if (data.size() == 8 && value >= 0) {
                auto &entries = tabs[id].entries;
                entries.erase(entries.lowerBound(value), entries.end());
            } else
                incomplete = true;
            break;
        case 6:
            if (!update_chromium_navigation(tabs, data))
                incomplete = true;
            break;
        case 7:
            if (data.size() == 8)
                tabs[id].current = value;
            else
                incomplete = true;
            break;
        case 8:
            if (data.size() == 8)
                windows[id].selected = value;
            else
                incomplete = true;
            break;
        case 9:
            if (data.size() == 8)
                windows[id].type = value;
            else
                incomplete = true;
            break;
        case 11:
            if (data.size() == 8 && value > 0)
                prune_chromium_navigation(tabs[id], 0, value);
            else
                incomplete = true;
            break;
        case 16:
            if (data.size() >= 4)
                tabs.remove(id);
            else
                incomplete = true;
            break;
        case 17:
            if (data.size() >= 4)
                closed_windows.insert(id);
            else
                incomplete = true;
            break;
        case 20:
            if (data.size() == 4)
                active_window = id;
            else
                incomplete = true;
            break;
        case 21:
            if (data.size() == 16 || data.size() == 12) {
                constexpr qint64 unix_epoch_ms = 11644473600000;
                const auto time = qFromLittleEndian<qint64>(data.data() + data.size() - 8);
                tabs[id].last_active_ms = qMax(qint64{0}, time / 1000 - unix_epoch_ms);
            } else
                incomplete = true;
            break;
        case 24:
            if (data.size() == 12 && value >= 0 && session_int(data, 8) > 0)
                prune_chromium_navigation(tabs[id], value, session_int(data, 8));
            else
                incomplete = true;
            break;
        }
    }
    incomplete = incomplete || position != bytes.size();
    if (!initial_state || (launch && incomplete))
        return {};
    if (launch) {
        for (auto window = windows.cbegin(); window != windows.cend(); ++window)
            if (window->type == 0 && !closed_windows.contains(window.key()))
                launch->windows.insert(window.key(), {});
        if (launch->windows.size() > browser_import::window_limit)
            return {};
        for (auto tab = tabs.cbegin(); tab != tabs.cend(); ++tab) {
            launch->tabs.insert(tab.key());
            auto window = launch->windows.find(tab->window);
            if (window == launch->windows.end())
                continue;
            window->tabs.insert(tab.key());
            if (window->tabs.size() > browser_import::result_limit)
                return {};
            const auto entry = tab->entries.constFind(tab->current);
            if (tab->position >= 0 && entry != tab->entries.cend() && foradeck::valid_workspace_url(entry->url))
                window->urls.append(entry->url);
        }
        launch->valid = true;
        return {};
    }
    for (auto it = tabs.cbegin(); it != tabs.cend(); ++it) {
        const auto &tab = it.value();
        auto window = windows.find(tab.window);
        const auto entry = tab.entries.constFind(tab.current);
        if (window == windows.end() || window->type != 0 || closed_windows.contains(tab.window))
            continue;
        window->last_active_ms = qMax(window->last_active_ms, tab.last_active_ms);
        if (tab.position >= 0 && entry != tab.entries.cend())
            window->tabs.insert({tab.position, it.key()}, *entry);
    }
    QVector<browser_capture_window> result;
    for (auto entry = windows.cbegin(); entry != windows.cend(); ++entry) {
        const auto &data = entry.value();
        browser_capture_window window{family, {}, {}, {}};
        window.window_id = entry.key();
        window.last_active_ms = data.last_active_ms;
        window.was_active = active_window == entry.key();
        for (auto link = data.tabs.cbegin(); link != data.tabs.cend(); ++link)
            append_link(window, link.value(), link.key().first == data.selected);
        keep_window(result, std::move(window), incomplete);
    }
    if (incomplete)
        for (auto &window : result)
            window.truncated = true;
    return result;
}

QUrl tab_url(const QString &address) {
    QUrl url(address, QUrl::StrictMode);
    if (url.path().isEmpty())
        url.setPath("/");
    if ((url.scheme() == "https" && url.port() == 443) || (url.scheme() == "http" && url.port() == 80))
        url.setPort(-1);
    return url;
}

using window_tabs = QVector<std::pair<QUrl, qint64>>;

// Browsers can flush several launches at once. Each set must identify a different, unique
// new window; never infer a pairing from the order of the browser's windows.
QVector<qsizetype> match_tab_sets(const QVector<browser_tab_request> &requests, const QVector<window_tabs> &windows) {
    if (requests.isEmpty() || requests.size() != windows.size() || (windows.size() == 1 && windows.front().isEmpty()))
        return {};
    QSet<qsizetype> claimed;
    QVector<qsizetype> counts;
    for (const auto &request : requests) {
        if (request.urls.isEmpty())
            return {};
        QHash<QUrl, int> needed;
        for (const auto &url : request.urls)
            ++needed[tab_url(url)];
        qsizetype match = -1;
        for (qsizetype i = 0; i < windows.size(); ++i) {
            auto remaining = needed;
            qsizetype confirmed = 0;
            for (const auto &[url, accessed] : windows[i]) {
                if (remaining.isEmpty())
                    break;
                if (accessed < request.launched)
                    continue;
                auto hit = remaining.find(url);
                if (hit != remaining.end()) {
                    ++confirmed;
                    if (--hit.value() == 0)
                        remaining.erase(hit);
                }
            }
            // Partial overlap cannot identify a window in a multi-window flush.
            if (windows.size() == 1)
                return {confirmed};
            if (!remaining.isEmpty())
                continue;
            if (match >= 0 || claimed.contains(i))
                return {};
            match = i;
        }
        if (match < 0)
            return {};
        claimed.insert(match);
        counts.append(request.urls.size());
    }
    return counts;
}

// Firefox has no stable session window ID. Use current tab identities to account for every old window.
bool read_firefox_windows(firefox_tab_check &snapshot, QVector<window_tabs> *observed = nullptr,
                          const qint64 launched = 0) {
    const auto state = QJsonDocument::fromJson(firefox_json(read_session_file(snapshot.recovery))).object();
    const auto session = state.value("session").toObject();
    snapshot.session_start = session.value("startTime").toInteger();
    snapshot.updated = session.value("lastUpdate").toInteger();
    const auto windows = state.value("windows").toArray();
    if (snapshot.session_start <= 0 || snapshot.updated < snapshot.session_start || windows.isEmpty() ||
        windows.size() > browser_import::window_limit)
        return false;
    QSet<QUuid> seen;
    for (const auto &value : windows) {
        const auto window = value.toObject();
        if (window.value("isPrivate").toBool() || window.value("isPopup").toBool())
            continue;
        const auto tabs = window.value("tabs").toArray();
        if (tabs.size() > browser_import::result_limit)
            return false;
        QSet<QUuid> ids;
        window_tabs links;
        for (const auto &tab_data : tabs) {
            const auto tab = tab_data.toObject();
            const auto entries = tab.value("entries").toArray();
            const auto current = tab.value("index").toInt();
            if (current <= 0 || current > entries.size())
                continue;
            const auto entry = entries.at(current - 1).toObject();
            const QUuid id(entry.value("docshellUUID").toString());
            if (id.isNull() || seen.contains(id))
                return false;
            seen.insert(id);
            ids.insert(id);
            const auto accessed = tab.value("lastAccessed").toInteger();
            if (!observed || accessed < launched || accessed > snapshot.updated)
                continue;
            const auto address = entry.value("url").toString();
            if (foradeck::valid_workspace_url(address))
                links.emplaceBack(tab_url(address), accessed);
        }
        if (ids.isEmpty())
            return false;
        if (observed)
            observed->append(std::move(links));
        snapshot.windows.append(std::move(ids));
    }
    return true;
}
}

std::optional<firefox_tab_check> foradeck::begin_firefox_tab_check(const QString &directory) {
    if (directory.isEmpty())
        return std::nullopt;
    firefox_tab_check snapshot;
    snapshot.recovery = QDir(directory).filePath("sessionstore-backups/recovery.jsonlz4");
    if (QFileInfo::exists(snapshot.recovery) && !read_firefox_windows(snapshot))
        return std::nullopt;
    return snapshot;
}

bool foradeck::firefox_tabs_found(const firefox_tab_check &before, const QStringList &urls, const qint64 launched) {
    return browser_tabs_found(before, before.recovery, {{urls, launched}});
}

namespace {
QVector<qsizetype> firefox_tab_counts(const firefox_tab_check &before, const QVector<browser_tab_request> &requests) {
    firefox_tab_check after;
    after.recovery = before.recovery;
    QVector<window_tabs> observed;
    if (!read_firefox_windows(after, &observed, requests.front().launched) ||
        after.updated < requests.back().launched || after.updated <= before.updated ||
        after.updated > QDateTime::currentMSecsSinceEpoch() ||
        after.windows.size() != before.windows.size() + requests.size())
        return {};
    if (before.session_start ? after.session_start != before.session_start
                             : after.session_start < requests.front().launched)
        return {};

    QSet<qsizetype> retained;
    for (const auto &previous : before.windows) {
        qsizetype match = -1;
        for (qsizetype i = 0; i < after.windows.size(); ++i) {
            if (!previous.intersects(after.windows[i]))
                continue;
            if (match >= 0 || retained.contains(i))
                return {};
            match = i;
        }
        if (match < 0)
            return {};
        retained.insert(match);
    }
    QVector<window_tabs> added;
    for (qsizetype i = 0; i < observed.size(); ++i)
        if (!retained.contains(i))
            added.append(std::move(observed[i]));
    return match_tab_sets(requests, added);
}
}

std::optional<browser_tab_check> foradeck::begin_browser_tab_check(const QString &directory, const QString &family,
                                                                   const bool cold) {
    if (family == "firefox") {
        auto check = begin_firefox_tab_check(directory);
        if (check)
            return browser_tab_check{std::move(*check)};
        return {};
    }
    if (directory.isEmpty() || !chromium_family(family))
        return {};
    const QFileInfo file(latest_chromium_session(directory));
    chromium_tab_check check{directory, family, file.fileName(), file.lastModified().toMSecsSinceEpoch(), {}, {}, cold};
    if (!cold) {
        chromium_launch_state initial;
        chromium_windows(read_session_file(file.filePath()), family, &initial);
        if (!initial.valid || initial.windows.isEmpty())
            return {};
        for (auto window = initial.windows.cbegin(); window != initial.windows.cend(); ++window)
            check.windows.insert(window.key());
        check.tabs = std::move(initial.tabs);
    }
    return browser_tab_check{std::move(check)};
}

QString foradeck::browser_tab_check_file(const browser_tab_check &before) {
    if (const auto *firefox = std::get_if<firefox_tab_check>(&before))
        return firefox->recovery;
    return latest_chromium_session(std::get<chromium_tab_check>(before).directory);
}

bool foradeck::browser_tabs_found(const browser_tab_check &before, const QString &path,
                                  const QVector<browser_tab_request> &requests) {
    const auto counts = browser_tab_counts(before, path, requests);
    return !counts.isEmpty() && std::ranges::equal(counts, requests, {}, std::identity{},
                                                   [](const auto &request) { return request.urls.size(); });
}

QVector<qsizetype> foradeck::browser_tab_counts(const browser_tab_check &before, const QString &path,
                                                const QVector<browser_tab_request> &requests) {
    if (requests.isEmpty())
        return {};
    if (const auto *firefox = std::get_if<firefox_tab_check>(&before))
        return firefox_tab_counts(*firefox, requests);
    const auto &check = std::get<chromium_tab_check>(before);
    const QFileInfo file(path);
    const auto modified = file.lastModified().toMSecsSinceEpoch();
    const auto name = file.fileName();
    // At cold start, a previous run's file may contain the same URLs. It is not evidence for this run.
    const auto session_id = [](const QString &filename) {
        return filename.startsWith("Session_") ? QStringView(filename).sliced(8).toULongLong() : 0ULL;
    };
    if (!file.isFile() || modified < requests.back().launched || modified < check.modified ||
        modified > QDateTime::currentMSecsSinceEpoch() ||
        (check.cold && session_id(name) <= session_id(check.session_name)))
        return {};
    chromium_launch_state after;
    chromium_windows(read_session_file(path), check.family, &after);
    if (!after.valid || after.windows.size() != check.windows.size() + requests.size())
        return {};
    for (const auto old : check.windows)
        if (!after.windows.contains(old))
            return {};
    QVector<window_tabs> added;
    for (auto window = after.windows.cbegin(); window != after.windows.cend(); ++window) {
        if (check.windows.contains(window.key()))
            continue;
        if (check.tabs.intersects(window->tabs))
            return {}; // Moving existing tabs is not opening this set.
        auto &links = added.emplaceBack();
        for (const auto &url : window->urls)
            links.emplaceBack(tab_url(url), modified);
    }
    return match_tab_sets(requests, added);
}

bool foradeck::newer_browser_window(const browser_capture_window &left, const browser_capture_window &right) {
    const auto rank = [](const browser_capture_window &window) {
        return std::tuple(window.source != browser_capture_source::saved_session,
                          window.last_active_ms > 0 ? window.last_active_ms : window.saved_at_ms, window.was_active,
                          window.saved_at_ms);
    };
    return rank(left) > rank(right);
}

QUrl foradeck::browser_favicon_url(const QString &source, const QString &page) {
    if (source.startsWith("data:image/") && source.size() <= 256 * 1024)
        return QUrl(source, QUrl::StrictMode);
    if (!valid_workspace_url(source))
        return {};
    const QUrl icon(source);
    const QUrl address(page);
    const int default_port = address.scheme() == "https" ? 443 : 80;
    if (icon.scheme() != address.scheme() || icon.host() != address.host() ||
        icon.port(default_port) != address.port(default_port))
        return {};
    return icon.adjusted(QUrl::RemoveFragment);
}

namespace {
constexpr qsizetype favicon_budget = 8 * 1024 * 1024;

void load_favicons(const QString &profile_directory, const QString &family, QVector<browser_capture_window> &windows,
                   qsizetype &remaining, std::stop_token stop) {
    if (windows.isEmpty() || stop.stop_requested())
        return;
    for (auto &window : windows) {
        for (auto &link : window.links) {
            if (stop.stop_requested())
                return;
            link.favicon = foradeck::browser_favicon_url(link.favicon.toString(QUrl::FullyEncoded), link.url);
            if (link.favicon.scheme() == "data") {
                const auto bytes = link.favicon.toEncoded().size();
                if (bytes > remaining)
                    link.favicon.clear();
                else
                    remaining -= bytes;
            }
        }
    }
    if (remaining == 0 || profile_directory.isEmpty())
        return;
    const bool firefox = family == "firefox";
    const auto path = QDir(profile_directory).filePath(firefox ? "favicons.sqlite" : "Favicons");
    sqlite3 *raw = nullptr;
    const auto status =
        sqlite3_open_v2(path.toUtf8().constData(), &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_PRIVATECACHE, nullptr);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, &sqlite3_close);
    if (status == SQLITE_OK) {
        sqlite3_progress_handler(
            db.get(), 1000, [](void *token) -> int { return static_cast<std::stop_token *>(token)->stop_requested(); },
            &stop);
        try {
            QHash<QString, QByteArray> cache;
            foradeck::SqliteStatement icon(
                db.get(), firefox ? "SELECT COALESCE("
                                    "(SELECT data FROM moz_icons WHERE icon_url = ?2"
                                    " AND length(data) BETWEEN 1 AND ?3 ORDER BY abs(width - 32) LIMIT 1),"
                                    "(SELECT i.data FROM moz_pages_w_icons p"
                                    " JOIN moz_icons_to_pages m ON m.page_id = p.id"
                                    " JOIN moz_icons i ON i.id = m.icon_id WHERE p.page_url = ?1"
                                    " AND length(i.data) BETWEEN 1 AND ?3 ORDER BY abs(i.width - 32)"
                                    " LIMIT 1))"
                                  : "SELECT b.image_data FROM icon_mapping m JOIN favicon_bitmaps b"
                                    " ON m.icon_id = b.icon_id WHERE m.page_url = ?1"
                                    " AND length(b.image_data) BETWEEN 1 AND ?2"
                                    " ORDER BY abs(b.width - 32), b.last_updated DESC LIMIT 1");
            for (auto &window : windows)
                for (auto &link : window.links) {
                    if (stop.stop_requested())
                        return;
                    if (!link.favicon_data.isEmpty() || link.favicon.scheme() == "data")
                        continue;
                    const auto page = QUrl(link.url).adjusted(QUrl::RemoveFragment).toString(QUrl::FullyEncoded);
                    if (const auto found = cache.constFind(page); found != cache.cend()) {
                        link.favicon_data = *found;
                        continue;
                    }
                    if (remaining == 0)
                        continue;
                    icon.bind(1, page);
                    if (firefox)
                        icon.bind(2, link.favicon.toString(QUrl::FullyEncoded));
                    icon.bind(firefox ? 3 : 2, std::min(remaining, qsizetype{256 * 1024}));
                    if (icon.next()) {
                        auto data = icon.blob(0);
                        if (data.size() <= remaining) {
                            remaining -= data.size();
                            link.favicon_data = std::move(data);
                        }
                    }
                    icon.reset();
                    cache.insert(page, link.favicon_data);
                }
        } catch (const std::runtime_error &) {
            // A running browser may hold the cache locked.
        }
    }
}

QVector<browser_capture_window> profile_windows(const QString &profile_directory, const QString &family,
                                                const std::stop_token stop) {
    if (profile_directory.isEmpty() || stop.stop_requested())
        return {};
    if (family == "firefox")
        return firefox_windows(QDir(profile_directory), stop);
    if (!chromium_family(family))
        return {};
    const auto path = latest_chromium_session(profile_directory);
    if (path.isEmpty())
        return {};
    auto windows = chromium_windows(read_session_file(path), family, nullptr, stop);
    const auto saved_at = QFileInfo(path).lastModified().toMSecsSinceEpoch();
    for (auto &window : windows)
        window.saved_at_ms = saved_at;
    return windows;
}
}

qsizetype foradeck::load_browser_favicons(const QString &profile_directory, const QString &family,
                                          QVector<browser_capture_window> &windows, const std::stop_token stop) {
    auto remaining = favicon_budget;
    load_favicons(profile_directory, family, windows, remaining, stop);
    return remaining;
}

QVector<browser_capture_window> foradeck::read_browser_session(const QString &profile_directory,
                                                               const QString &family) {
    auto windows = profile_windows(profile_directory, family, {});
    load_browser_favicons(profile_directory, family, windows);
    return windows;
}

QVector<browser_capture_window> foradeck::read_browser_profiles(const QVector<std::pair<QString, QString>> &directories,
                                                                const QString &family, const std::stop_token stop,
                                                                const bool latest_only) {
    QVector<browser_capture_window> result;
    QString latest_directory;
    auto remaining = favicon_budget;
    for (const auto &[profile, directory] : directories) {
        if (stop.stop_requested())
            return {};
        // The Opera root is an alternate layout. Prefer a readable Default session when both are available.
        if (profile == "profile:." && !result.isEmpty())
            continue;
        auto windows = profile_windows(directory, family, stop);
        for (auto &window : windows) {
            window.profile_id = profile;
            window.source = browser_capture_source::saved_session;
        }
        if (latest_only) {
            const auto latest = std::ranges::min_element(windows, newer_browser_window);
            if (latest != windows.end() && (result.isEmpty() || newer_browser_window(*latest, result.front()))) {
                latest_directory = directory;
                result.clear();
                result.append(std::move(*latest));
            }
        } else {
            load_favicons(directory, family, windows, remaining, stop);
            result.append(std::move(windows));
        }
    }
    if (latest_only)
        load_favicons(latest_directory, family, result, remaining, stop);
    if (stop.stop_requested())
        return {};
    return result;
}
