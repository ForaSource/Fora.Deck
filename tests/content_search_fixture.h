#ifndef FORADECK_CONTENT_SEARCH_FIXTURE_H
#define FORADECK_CONTENT_SEARCH_FIXTURE_H

#include <filesystem>
#include <QDir>
#include <QFileInfo>

// Tests use an explicitly supplied offline model. Do not fetch weights in CI.
inline bool install_test_model(const QString &fixture, const QString &folder) {
    if (!QDir().mkpath(folder))
        return false;
    for (const auto *name : {"tokenizer.json", "text_model.onnx", "vision_model.onnx"}) {
        const auto from = fixture + "/model/" + name;
        const auto to = folder + '/' + name;
        std::error_code error;
        std::filesystem::create_hard_link(QFileInfo(from).filesystemFilePath(), QFileInfo(to).filesystemFilePath(),
                                          error);
        if (error && !QFile::copy(from, to))
            return false;
    }
    return true;
}
#endif
