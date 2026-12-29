#include <algorithm>
#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImageReader>
#include <QPainter>
#include <QSaveFile>
#include <QWidget>

#include "plugin_background.h"
#include "PluginApi.h"
#include "PluginPackage.h"

namespace {
constexpr qint64 byte_limit = 16 * 1024 * 1024;
constexpr qint64 pixel_limit = 24'000'000;
constexpr int edge_limit = 8192;
const QString package_marker = QStringLiteral("ForaDeckPackage");

bool managed_copy(const QString &path) {
    // A name collision is not consent to modify an unrelated picture in the profile.
    const QFileInfo info(path);
    if (path.isEmpty() || info.isSymLink() || !info.isFile() || info.size() > byte_limit)
        return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.peek(8) != "\x89PNG\r\n\x1a\n")
        return false;
    QImageReader reader(&file, "png");
    reader.setAutoDetectImageFormat(false);
    const auto size = reader.size();
    if (size.isEmpty() || size.width() > 2560 || size.height() > 1600)
        return false;
    const auto marker = reader.text(package_marker).toLatin1();
    return marker.size() == 64 && QByteArray::fromHex(marker).toHex() == marker;
}

// Bound contrast for any possible pixel (including transparency) without inspecting the user's photograph.
int readable_opacity(const QColor &base, const QColor &foreground, double minimum, int requested) {
    using namespace foradeck::plugin_api;
    if (!foreground.isValid())
        return requested;
    const bool dark = luminance(base) < luminance(foreground);
    const auto channel = [dark](int value, int opacity) {
        return dark ? value + ((255 - value) * opacity + 99) / 100 : value * (100 - opacity) / 100;
    };
    int low = 0;
    int high = requested;
    while (low < high) {
        const int middle = (low + high + 1) / 2;
        const QColor worst(channel(base.red(), middle), channel(base.green(), middle), channel(base.blue(), middle));
        if ((luminance(worst) < luminance(foreground)) == dark && contrast(worst, foreground) >= minimum)
            low = middle;
        else
            high = middle - 1;
    }
    return low;
}

QRectF aligned_rect(const QSizeF &bounds, const QSizeF &size, const QString &position) {
    const auto dx = bounds.width() - size.width();
    const auto dy = bounds.height() - size.height();
    return {{position == "left"    ? 0
             : position == "right" ? dx
                                   : dx / 2,
             position == "top"      ? 0
             : position == "bottom" ? dy
                                    : dy / 2},
            size};
}
}

QString plugin_background::copy_path(const QString &profile, const QString &id, bool create) {
    if (!foradeck::valid_plugin_id(id))
        return {};
    const auto root = QFileInfo(profile).canonicalFilePath();
    if (root.isEmpty())
        return {};
    QDir directory(root);
    const QString folder = QStringLiteral("plugin-backgrounds");
    if (create && !directory.exists(folder) && !directory.mkdir(folder))
        return {};
    const QFileInfo parent(directory.filePath(folder));
    if (!parent.isDir() || parent.isSymLink() || parent.canonicalFilePath() != parent.absoluteFilePath())
        return {};
    // Keep at most one user-managed slot per ID, including across package updates.
    const QFileInfo file(QDir(parent.absoluteFilePath()).filePath("theme-" + id + ".png"));
    if (file.isSymLink() || (file.exists() && (!file.isFile() || file.canonicalPath() != parent.absoluteFilePath())))
        return {};
    return file.absoluteFilePath();
}

QImage plugin_background::read_image(const QString &path, const QByteArray &expected_digest) {
    if (path.isEmpty() || !QDir::isAbsolutePath(path))
        return {};
    const QFileInfo info(path);
    if (!info.isFile() || info.isSymLink() || info.size() <= 0 || info.size() > byte_limit)
        return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    auto bytes = file.read(byte_limit + 1);
    if (bytes.size() > byte_limit || file.error() != QFileDevice::NoError)
        return {};
    const bool png = bytes.startsWith("\x89PNG\r\n\x1a\n");
    if (!png && !bytes.startsWith("\xff\xd8\xff"))
        return {};
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, png ? "png" : "jpeg");
    reader.setAutoDetectImageFormat(false);
    reader.setAutoTransform(true);
    const auto size = reader.size();
    if (size.isEmpty() || size.width() > edge_limit || size.height() > edge_limit ||
        qint64(size.width()) * size.height() > pixel_limit)
        return {};
    auto decoded = reader.read();
    if (decoded.isNull() ||
        (!expected_digest.isEmpty() && decoded.text(package_marker) != QString::fromLatin1(expected_digest.toHex())))
        return {};
    // Redraw just the pixels. Do not retain source paths, text chunks, location or camera metadata.
    auto output_size = decoded.size();
    if (output_size.width() > 2560 || output_size.height() > 1600)
        output_size.scale(2560, 1600, Qt::KeepAspectRatio);
    QImage pixels(output_size.expandedTo({1, 1}), QImage::Format_ARGB32_Premultiplied);
    if (pixels.isNull())
        return {};
    pixels.fill(Qt::transparent);
    QPainter painter(&pixels);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(pixels.rect(), decoded);
    painter.end();
    return pixels;
}

bool plugin_background::save_image(const QString &path, QImage image, const QByteArray &digest) {
    if (path.isEmpty() || image.isNull() || digest.size() != 32 || (QFileInfo::exists(path) && !managed_copy(path)))
        return false;
    image.setText(package_marker, QString::fromLatin1(digest.toHex()));
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && image.save(&file, "PNG") && file.size() <= byte_limit && file.commit();
}

bool plugin_background::remove_copy(const QString &path) {
    return managed_copy(path) && QFile::remove(path);
}

void plugin_background::paint(QWidget &target, const QJsonObject &wallpaper, const QJsonObject &colors,
                              const QImage &image, bool navigation) {
    const auto use_image = wallpaper.contains("image") && !image.isNull();
    if ((!use_image && !wallpaper.contains("gradient")) || target.size().isEmpty())
        return;
    const auto palette = qApp->palette();
    const auto color = [&](const char *key, QPalette::ColorRole role) {
        return colors.isEmpty() ? palette.color(role) : QColor(colors.value(key).toString());
    };
    const auto base = navigation ? color("background", QPalette::Window) : color("surface", QPalette::Base);
    const auto text = color("text", QPalette::Text);
    const auto muted = colors.isEmpty() ? palette.color(QPalette::PlaceholderText)
                                        : QColor(colors.value("mutedText").toString(colors.value("text").toString()));
    int opacity = readable_opacity(base, text, 4.5, wallpaper.value("opacity").toInt(35));
    opacity = readable_opacity(base, muted, 4.5, opacity);
    opacity = readable_opacity(base, color("accent", QPalette::Link), 3, opacity);
    opacity = readable_opacity(base, QColor(colors.value("favorite").toString()), 3, opacity);
    if (!opacity)
        return;
    QPainter painter(&target);
    painter.fillRect(target.rect(), base);
    painter.setOpacity(opacity / 100.0);
    if (use_image) {
        const auto options = wallpaper.value("image").toObject();
        const auto position = options.value("position").toString();
        const QSizeF pixels = image.size();
        const QSizeF bounds = target.size();
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        if (options.value("fit") == "contain")
            painter.drawImage(aligned_rect(bounds, pixels.scaled(bounds, Qt::KeepAspectRatio), position), image);
        else
            painter.drawImage(target.rect(), image,
                              aligned_rect(pixels, bounds.scaled(pixels, Qt::KeepAspectRatio), position));
    } else {
        const auto gradient = wallpaper.value("gradient").toObject();
        const auto direction = gradient.value("direction").toString();
        QLinearGradient fill(0, 0, direction == "vertical" ? 0 : target.width(),
                             direction == "horizontal" ? 0 : target.height());
        fill.setColorAt(0, QColor(gradient.value("from").toString()));
        fill.setColorAt(1, QColor(gradient.value("to").toString()));
        painter.fillRect(target.rect(), fill);
    }
}
