#ifndef FORADECK_FILE_COLLECTION_H
#define FORADECK_FILE_COLLECTION_H

#include <QSet>
#include <QString>

enum class file_search_target {
    names,
    everywhere,
    content,
    photos,
    video,
    documents,
    ocr,
    speech,
    recent,
    quick_start
};

// An extra restriction over an already authorized search. A saved rule never grants access to a folder.
struct file_collection {
    file_search_target target = file_search_target::everywhere;
    QString folder;
    QSet<QString> extensions;
    QSet<QString> excluded;
    int sort_mode = 0;
    bool paused = false;
    bool pictures = false;
    // Rules saved before expression filters used punctuation and operator names as ordinary text.
    bool expressions = true;

    static bool valid_query(const QString &query);
    bool accepts_query(const QString &query) const;
    bool accepts(const QString &path) const;
    bool operator==(const file_collection &) const = default;
    QString serialize() const;
    static file_collection parse(const QString &text);
};
#endif
