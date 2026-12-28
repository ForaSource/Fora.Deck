#ifndef FORADECK_SEARCH_PREVIEW_H
#define FORADECK_SEARCH_PREVIEW_H

#include <QWidget>

#include "ContentDocuments.h"
#include "SearchResults.h"

class QMimeData;
class QLabel;
class QComboBox;
class QPlainTextEdit;
class QPushButton;
class PreviewImage;

namespace search_preview {
using image_decoder = std::function<QImage(const QString &, const content_index::cancellation &)>;
using frame_decoder = std::function<QImage(const QString &, qint64, const content_index::cancellation &)>;
QString media_time(qint64 milliseconds);
QString play_label(qint64 milliseconds);
void play_at(DesktopService &service, const search_entry &entry, qint64 milliseconds);
void copy_time(DesktopService &service, const search_entry &entry, qint64 milliseconds);
void attach(DesktopService &service, const search_entry &entry);
bool confirm_saved_drive(DesktopService &service, const QString &path, QWidget *parent);
bool current(DesktopService &service, const search_entry &entry, bool report = true);
QMimeData *file_data(DesktopService &service, const search_entry &entry);
void copy_file(DesktopService &service, const search_entry &entry);
void copy_image(DesktopService &service, const search_entry &entry, bool from_menu = false);
void copy_image(DesktopService &service, const search_entry &entry, bool from_menu, image_decoder decode);
void copy_excerpt(DesktopService &service, const search_entry &entry, bool include_source = false,
                  const QString &selection = {});
void reveal(DesktopService &service, const search_entry &entry);
QDialog *open(DesktopService &service, const search_entry &entry, QWidget *owner);
}

// The library inspector and the keyboard preview use the same validated file snapshot.
class SearchPreview final : public QWidget {
    DesktopService &service;
    const bool enlarged;
    const search_preview::frame_decoder read_frame;
    const std::function<bool()> can_seek;
    search_entry item;
    PreviewImage *image;
    QLabel *status;
    QLabel *speech_hint;
    QPlainTextEdit *quote;
    QPushButton *copy_pixels;
    QPushButton *copy_text;
    QPushButton *copy_source;
    QComboBox *moments;
    QPushButton *copy_moment;
    QPushButton *play;
    QWidget *pdf_tools;
    QLabel *position;
    QPushButton *previous;
    QPushButton *next;
    QPushButton *zoom;
    QVector<content_documents::pdf_match> matches;
    int current_match = 0;
    QString quote_location;
    QPushButton *expand;
    QTimer delay;
    std::shared_ptr<std::atomic_bool> cancelled;
    void read();
    void update_quote(const QString &context, const QVector<QPair<int, int>> &highlights);
    void copy_quote(bool include_source);
    void update_moment();
    void choose_match(int index);
    void update_pdf_tools(bool focus);
    void clear_request();

public:
    SearchPreview(DesktopService &service, bool enlarged, QWidget *parent, QWidget *fixed_actions = nullptr);
    SearchPreview(DesktopService &service, bool enlarged, QWidget *parent, QWidget *fixed_actions,
                  search_preview::frame_decoder read_frame, std::function<bool()> can_seek);
    ~SearchPreview() override;
    void set_entry(const search_entry &entry);
};

#endif
