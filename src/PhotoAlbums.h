#ifndef FORADECK_PHOTO_ALBUMS_H
#define FORADECK_PHOTO_ALBUMS_H

#include "Archive.h"

struct content_scope;

namespace photo_albums {
enum class origin { camera, digitized, metadata, folder, file_name, stamp, created, modified };

struct clue {
    origin source;
    int year;
    QString text;
};

struct photo {
    QString relative;
    QVector<clue> clues;
    int suggested_year = 0;
    bool possible_scan = false;
    bool conflicting = false;
};

struct album {
    archive::folder source;
    archive::folder destination;
    QStringList events;
    QStringList examples;
    QSet<int> years;
    int shared_files = 0;
    int matching_names = 0;
    bool matching_folder = false;
};

struct assessment {
    QVector<photo> photos;
    QVector<album> albums;
    int suggested_year = 0;
    int recognized = 0;
    bool limited = false;
    QString error;
};

bool media_file(const QString &path);
// Only inspect a completed, user-authorized comparison. A null scope forbids OCR access.
assessment inspect(const archive::report &comparison, const content_scope *ocr, const archive::control &job = {});
QVector<album> ranked(const assessment &result, int confirmed_year);
}

#endif
