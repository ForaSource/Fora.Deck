#pragma once

#include <QByteArray>
#include <QtEndian>

#include "SqliteHelpers.h"

inline QByteArray firefox_session_fixture(const QByteArray &json) {
    QByteArray bytes("mozLz40\0", 8);
    char encoded[4];
    qToLittleEndian<quint32>(json.size(), encoded);
    bytes.append(encoded, 4);
    const auto literals = qMin<qsizetype>(json.size(), 15);
    bytes.append(static_cast<char>(literals << 4));
    if (literals == 15) {
        auto extra_length = json.size() - literals;
        while (extra_length >= 255) {
            bytes.append(static_cast<char>(255));
            extra_length -= 255;
        }
        bytes.append(static_cast<char>(extra_length));
    }
    bytes.append(json);
    return bytes;
}

inline QByteArray chromium_session_fixture(const QByteArray &first_url = "https://example.org/first",
                                           const qint64 last_active = 0, const int window = 1,
                                           const bool colliding_positions = false) {
    QByteArray bytes = QByteArray::fromHex("534e535303000000");
    const auto append_int = [](QByteArray &target, const quint32 value) {
        char encoded[4];
        qToLittleEndian(value, encoded);
        target.append(encoded, 4);
    };
    const auto command = [&](const quint8 id, const QByteArray &payload) {
        char size[2];
        qToLittleEndian<quint16>(payload.size() + 1, size);
        bytes.append(size, 2);
        bytes.append(static_cast<char>(id));
        bytes.append(payload);
    };
    const auto indices = [&](const quint8 id, const int first, const int second) {
        QByteArray payload;
        append_int(payload, first);
        append_int(payload, second);
        command(id, payload);
    };
    const auto navigation = [&](const int tab, const int index, const QByteArray &url) {
        QByteArray pickle;
        append_int(pickle, tab);
        append_int(pickle, index);
        append_int(pickle, url.size());
        pickle.append(url);
        while (pickle.size() % 4)
            pickle.append('\0');
        append_int(pickle, 4);
        pickle.append(QByteArray::fromHex("7000610067006500"));
        QByteArray payload;
        append_int(payload, pickle.size());
        command(6, payload + pickle);
    };

    indices(9, window, 0);
    indices(0, window, 20);
    indices(0, window, 10);
    indices(0, window, 30);
    indices(2, 20, 0);
    indices(2, 10, colliding_positions ? 0 : 1);
    indices(2, 30, 2);
    indices(7, 20, 0);
    indices(7, 10, 1);
    indices(7, 30, 0);
    indices(8, window, 1);
    if (colliding_positions) {
        indices(0, window, 40);
        indices(2, 40, 1);
        indices(7, 40, 0);
        navigation(40, 0, "file:///local");
        QByteArray active;
        append_int(active, window);
        command(20, active);
    }
    navigation(20, 0, first_url);
    navigation(10, 0, "https://example.org/old");
    navigation(10, 1, "https://example.org/second");
    navigation(30, 0, "https://example.org/closed");
    QByteArray activity(16, '\0');
    qToLittleEndian<qint32>(10, activity.data());
    qToLittleEndian(last_active, activity.data() + 8);
    command(21, activity);
    command(255, {});
    QByteArray closed_tab;
    append_int(closed_tab, 30);
    closed_tab.append(12, '\0');
    command(16, closed_tab);
    return bytes;
}

inline QByteArray chromium_window_fixture(const int window, const int first_tab, const QList<QByteArray> &urls,
                                          const int type = 0) {
    QByteArray bytes = QByteArray::fromHex("534e535303000000");
    const auto put = [](QByteArray &data, const qint32 value) {
        char encoded[4];
        qToLittleEndian(value, encoded);
        data.append(encoded, 4);
    };
    const auto command = [&](const quint8 id, const QByteArray &payload) {
        char encoded[2];
        qToLittleEndian<quint16>(payload.size() + 1, encoded);
        bytes.append(encoded, 2);
        bytes.append(static_cast<char>(id));
        bytes.append(payload);
    };
    const auto indices = [&](const quint8 id, const int first, const int second) {
        QByteArray payload;
        put(payload, first);
        put(payload, second);
        command(id, payload);
    };
    indices(9, window, type);
    for (qsizetype i = 0; i < urls.size(); ++i) {
        const int tab = first_tab + static_cast<int>(i);
        indices(0, window, tab);
        indices(2, tab, static_cast<int>(i));
        indices(7, tab, 0);
        QByteArray pickle;
        put(pickle, tab);
        put(pickle, 0);
        put(pickle, urls[i].size());
        pickle.append(urls[i]);
        while (pickle.size() % 4)
            pickle.append(char{0});
        put(pickle, 0);
        QByteArray size;
        put(size, pickle.size());
        command(6, size + pickle);
    }
    command(255, {});
    return bytes;
}

inline QByteArray chromium_many_windows_fixture(const int count) {
    auto bytes = chromium_session_fixture("https://example.org/first", 0, count, true);
    for (int id = 1; id < count; ++id)
        bytes += chromium_window_fixture(id, 100 + id, {"https://example.org/first"}).mid(8);
    return bytes;
}

inline bool write_chromium_favicon_fixture(const QString &path, const QByteArray &png, const int pages = 0) {
    sqlite3 *raw = nullptr;
    const auto status =
        sqlite3_open_v2(path.toUtf8().constData(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, &sqlite3_close);
    if (status != SQLITE_OK)
        return false;
    foradeck::sqlite_execute(
        db.get(), "CREATE TABLE icon_mapping(page_url TEXT, icon_id INTEGER);"
                  "CREATE TABLE favicon_bitmaps(icon_id INTEGER, image_data BLOB, width INTEGER, last_updated INTEGER);"
                  "INSERT INTO icon_mapping VALUES('https://example.org/second',1);");
    foradeck::SqliteStatement page(db.get(), "INSERT INTO icon_mapping VALUES(?,1);");
    for (int i = 0; i < pages; ++i) {
        page.bind(1, QString("https://example.org/%1").arg(i));
        page.next();
        page.reset();
    }
    foradeck::SqliteStatement insert(db.get(), "INSERT INTO favicon_bitmaps VALUES(1,?,16,1);");
    insert.bind_blob(1, png);
    insert.next();
    return true;
}
