#ifndef FORADECK_FILE_SEARCH_SETUP_H
#define FORADECK_FILE_SEARCH_SETUP_H

#include <QSettings>
#include <QVariantMap>

namespace file_search_setup {
// A welcome screen or another search window can change access while this form is open.
// Ignore live actions such as pausing indexing and clearing recent items.
inline QVariantMap permissions(const QSettings &settings) {
    QVariantMap result;
    for (const auto *key : {"files/mode", "files/roots", "files/exclusions", "files/hidden_recent", "content/binding",
                            "content/limited", "content/roots", "content/volumes", "content/enabled",
                            "content/documents", "content/ocr", "content/photos", "content/video", "content/speech"})
        result.insert(key, settings.value(key));
    return result;
}
}

#endif
