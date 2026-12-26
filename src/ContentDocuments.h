#ifndef FORADECK_CONTENT_DOCUMENTS_H
#define FORADECK_CONTENT_DOCUMENTS_H

#include <functional>
#include <QImage>
#include <QString>
#include <QVector>

namespace content_documents {
struct pdf_match {
    int page;
    int start;
    int length;
};
inline constexpr int pdf_match_limit = 1000;
struct pdf_page {
    QImage image;
    QRect focus;
    QString context;
    QVector<QPair<int, int>> highlights;
};
pdf_page render_page(const QString &path, const QVector<pdf_match> &matches, int selected, int maximum_side,
                     const std::function<bool()> &cancelled);
bool supported(const QString &extension);
QString extract(const QString &path, const std::function<bool()> &cancelled);
}
#endif
