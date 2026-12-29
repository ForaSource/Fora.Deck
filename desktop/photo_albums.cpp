#include <algorithm>
#include <atomic>
#include <memory>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QPlainTextEdit>
#include <QTableWidget>
#include <QTabWidget>
#include <QtConcurrentRun>

#include "DesktopService.h"
#include "photo_albums.h"
#include "PhotoAlbums.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;
using namespace photo_albums;

QString label_for(origin source, bool scan) {
    switch (source) {
    case origin::camera:
        return scan ? QCoreApplication::translate("Fora.Deck", "EXIF capture (possible scan)")
                    : QCoreApplication::translate("Fora.Deck", "EXIF capture");
    case origin::digitized:
        return QCoreApplication::translate("Fora.Deck", "EXIF digitization");
    case origin::metadata:
        return QCoreApplication::translate("Fora.Deck", "EXIF modification");
    case origin::folder:
        return QCoreApplication::translate("Fora.Deck", "Folder name");
    case origin::file_name:
        return QCoreApplication::translate("Fora.Deck", "File name");
    case origin::stamp:
        return QCoreApplication::translate("Fora.Deck", "Possible stamp (OCR)");
    case origin::created:
        return QCoreApplication::translate("Fora.Deck", "File created here (may be a copy)");
    case origin::modified:
        return QCoreApplication::translate("Fora.Deck", "File modified");
    }
    return {};
}

QString photo_details(const photo &item) {
    QStringList lines{QDir::toNativeSeparators(item.relative)};
    for (const auto &clue : item.clues)
        lines.append(label_for(clue.source, item.possible_scan) + " · " + clue.text);
    return lines.join('\n');
}

QString reasons(const album &item) {
    QStringList text;
    if (item.shared_files)
        text.append(QCoreApplication::translate("Fora.Deck", "Exact file matches: %1").arg(item.shared_files));
    if (item.matching_folder)
        text.append(QCoreApplication::translate("Fora.Deck", "Matching folder name"));
    auto years = item.years.values();
    std::sort(years.begin(), years.end());
    for (int year : std::as_const(years))
        text.append(QString::number(year));
    if (!item.events.isEmpty())
        text.append(item.events.join(", "));
    if (item.matching_names)
        text.append(QCoreApplication::translate("Fora.Deck", "Matching file names: %1").arg(item.matching_names));
    return text.join(" · ");
}

QTableWidget *make_table(const QStringList &columns, const QString &name, const QString &caption) {
    auto *table = new QTableWidget(0, int(columns.size()));
    table->setObjectName(name);
    table->setAccessibleName(caption);
    table->setHorizontalHeaderLabels(columns);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setTabKeyNavigation(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setWordWrap(false);
    table->setShowGrid(false);
    table->setTextElideMode(Qt::ElideMiddle);
    table->verticalHeader()->hide();
    table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setColumnWidth(0, 300);
    table->setColumnWidth(1, 200);
    return table;
}

void fill_row(QTableWidget *table, int row, const QStringList &contents) {
    for (int column = 0; column < contents.size(); ++column) {
        auto *item = new QTableWidgetItem(contents.at(column));
        item->setToolTip(item->text().toHtmlEscaped());
        table->setItem(row, column, item);
    }
}

using on_choice = std::function<void(const archive::folder &, const archive::folder &)>;

class AlbumDialog final : public QDialog {
    DesktopService &service;
    archive::report comparison;
    on_choice chosen;
    QComboBox *year;
    QPushButton *use_ocr;
    QPushButton *accept_album;
    QLabel *summary;
    QLabel *note;
    QTabWidget *tabs;
    QTableWidget *options;
    QTableWidget *dates;
    QPlainTextEdit *details;
    QFutureWatcher<assessment> worker;
    std::shared_ptr<std::atomic_bool> cancelled = std::make_shared<std::atomic_bool>(false);
    content_scope approval;
    bool reading_ocr = false;
    assessment result;
    QVector<album> selected;

    bool can_read_ocr() const {
        const auto scope = service.files->analysis_scope();
        return scope.features.ocr && !scope.roots.isEmpty();
    }

    bool still_allowed() const {
        if (!reading_ocr)
            return true;
        const auto scope = service.files->analysis_scope();
        return scope.features.ocr && scope.roots == approval.roots && scope.exclusions == approval.exclusions &&
               scope.key == approval.key && scope.depths == approval.depths && scope.volumes == approval.volumes;
    }

    void update_selection() {
        const bool albums = tabs->currentIndex() == 0;
        const int row = albums ? options->currentRow() : dates->currentRow();
        accept_album->setEnabled(albums && row >= 0 && row < selected.size() && !worker.isRunning() &&
                                 !service.profile_busy() && !service.restart_required());
        details->clear();
        if (row < 0)
            return;
        if (albums && row < selected.size()) {
            const auto &item = selected.at(row);
            details->setPlainText(QCoreApplication::translate("Fora.Deck", "Source to recheck: %1")
                                      .arg(QDir::toNativeSeparators(item.source.path)) +
                                  '\n' +
                                  QCoreApplication::translate("Fora.Deck", "Existing album: %1")
                                      .arg(QDir::toNativeSeparators(item.destination.path)) +
                                  '\n' + reasons(item) + '\n' + item.examples.join(" · "));
        } else if (!albums && row < result.photos.size()) {
            details->setPlainText(photo_details(result.photos.at(row)));
        }
    }

    void show_options() {
        selected = ranked(result, year->currentData().toInt());
        options->setRowCount(0);
        options->setRowCount(int(selected.size()));
        for (int row = 0; row < selected.size(); ++row) {
            const auto &item = selected.at(row);
            const auto relative = QDir(comparison.target.path).relativeFilePath(item.destination.path);
            const auto display = relative == "." ? QFileInfo(item.destination.path).fileName() : relative;
            fill_row(options, row, {QDir::toNativeSeparators(display), reasons(item), item.examples.join(" · ")});
            options->item(row, 0)->setToolTip(QDir::toNativeSeparators(item.destination.path).toHtmlEscaped());
        }
        note->setText(
            selected.isEmpty()
                ? QCoreApplication::translate(
                      "Fora.Deck", "No matching existing albums. Try a different year or a narrower source folder.")
                : QCoreApplication::translate("Fora.Deck",
                                              "Select an existing album and review both paths below. Matching "
                                              "subfolders are paired to avoid duplicating a year."));
        tabs->setCurrentIndex(0);
        update_selection();
    }

    void completed() {
        if (cancelled->load())
            return;
        if (!still_allowed()) {
            reject();
            return;
        }
        result = worker.result();
        use_ocr->setEnabled(!reading_ocr && can_read_ocr());
        if (!result.error.isEmpty()) {
            summary->setText(result.error);
            return;
        }
        year->setEnabled(true);
        tabs->setEnabled(true);
        QSet<int> years;
        int conflicts = 0;
        dates->setRowCount(0);
        dates->setRowCount(int(result.photos.size()));
        for (int row = 0; row < result.photos.size(); ++row) {
            const auto &item = result.photos.at(row);
            for (const auto &clue : item.clues)
                if (clue.source == origin::camera || clue.source == origin::stamp || clue.source == origin::folder ||
                    clue.source == origin::file_name)
                    years.insert(clue.year);
            if (item.conflicting)
                ++conflicts;
            const auto proposal = item.suggested_year
                                      ? QCoreApplication::translate("Fora.Deck", "Possibly %1").arg(item.suggested_year)
                                      : QCoreApplication::translate("Fora.Deck", "Unknown");
            const auto status = item.conflicting ? QCoreApplication::translate("Fora.Deck", "Dates differ · Review")
                                : item.possible_scan ? QCoreApplication::translate("Fora.Deck", "Possible scan")
                                                     : QString{};
            fill_row(dates, row, {QDir::toNativeSeparators(item.relative), proposal, status});
        }
        for (const auto &album : std::as_const(result.albums))
            years.unite(album.years);
        auto ordered = years.values();
        std::sort(ordered.begin(), ordered.end(), std::greater<int>());
        {
            const QSignalBlocker blocker(year);
            year->clear();
            year->addItem(QCoreApplication::translate("Fora.Deck", "All matching years"), 0);
            for (int value : std::as_const(ordered))
                year->addItem(QString::number(value), value);
            year->setCurrentIndex(qMax(0, year->findData(result.suggested_year)));
        }
        auto status = QCoreApplication::translate("Fora.Deck", "Photos and videos: %1 · Different dates: %2")
                          .arg(result.photos.size())
                          .arg(conflicts);
        if (result.suggested_year)
            status += " · " + QCoreApplication::translate("Fora.Deck", "Possibly %1").arg(result.suggested_year);
        if (reading_ocr)
            status +=
                " · " + QCoreApplication::translate("Fora.Deck", "With recognized text: %1").arg(result.recognized);
        if (result.limited)
            status +=
                '\n' + QCoreApplication::translate(
                           "Fora.Deck",
                           "Partial suggestions. Some paths are unavailable, ambiguous or exceed the review limits.");
        summary->setText(status);
        show_options();
        if (selected.isEmpty() && !result.photos.isEmpty())
            tabs->setCurrentIndex(1);
    }

    void start(bool include_text) {
        if (worker.isRunning())
            return;
        reading_ocr = include_text && can_read_ocr();
        approval = reading_ocr ? service.files->analysis_scope() : content_scope{};
        year->setEnabled(false);
        use_ocr->setEnabled(false);
        tabs->setEnabled(false);
        accept_album->setEnabled(false);
        summary->setText(QCoreApplication::translate("Fora.Deck", "Looking for existing albums and photo dates…"));
        worker.setFuture(QtConcurrent::run([copy = comparison, scope = approval, use = reading_ocr, stop = cancelled] {
            return inspect(copy, use ? &scope : nullptr, {[stop] { return stop->load(); }, {}});
        }));
    }

public:
    AlbumDialog(DesktopService &service, QWidget *parent, archive::report comparison, on_choice chosen)
        : QDialog(parent), service(service), comparison(std::move(comparison)), chosen(std::move(chosen)) {
        setObjectName("archive_photo_albums");
        setProperty("foradeckPluginProtected", true);
        setWindowTitle(QCoreApplication::translate("Fora.Deck", "Existing albums and photo dates"));
        setAttribute(Qt::WA_DeleteOnClose);
        ui_context context;
        context.service = &service;
        context.settings = &service.settings;
        context.window = parent->window();
        prepare_dialog(this, context, {1000, 700}, {460, 420});
        auto *outer = new QVBoxLayout(this);
        auto *contents = new QWidget;
        auto *layout = new QVBoxLayout(contents);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(label(QCoreApplication::translate(
            "Fora.Deck", "Confirm a year for this comparison only. A visible date may be unrelated to the event. Photo "
                         "metadata and protected folders stay unchanged.")));
        auto *toolbar = new AdaptiveToolbar;
        auto *caption = label(QCoreApplication::translate("Fora.Deck", "Album year"), "muted");
        year = new QComboBox;
        year->setObjectName("album_year");
        caption->setBuddy(year);
        toolbar->addWidget(caption);
        toolbar->addWidget(year, 1);
        use_ocr = button(QCoreApplication::translate("Fora.Deck", "Check existing OCR for dates"));
        use_ocr->setObjectName("album_ocr");
        toolbar->addWidget(use_ocr);
        layout->addLayout(toolbar);
        layout->addWidget(
            label(QCoreApplication::translate("Fora.Deck", "OCR uses only previously recognized images in approved "
                                                           "search folders. It does not start recognition."),
                  "muted"));
        summary = label({}, "subheading");
        summary->setObjectName("album_summary");
        layout->addWidget(summary);
        tabs = new QTabWidget;
        tabs->setMinimumHeight(appearance::scaled(service.settings, 148));
        const auto albums_label = QCoreApplication::translate("Fora.Deck", "Matching albums");
        const auto dates_label = QCoreApplication::translate("Fora.Deck", "Date sources");
        options = make_table({QCoreApplication::translate("Fora.Deck", "Existing album"),
                              QCoreApplication::translate("Fora.Deck", "Why it matches"),
                              QCoreApplication::translate("Fora.Deck", "Examples")},
                             "album_options", albums_label);
        dates = make_table({QCoreApplication::translate("Fora.Deck", "Source"),
                            QCoreApplication::translate("Fora.Deck", "Suggested year"),
                            QCoreApplication::translate("Fora.Deck", "Status")},
                           "album_dates", dates_label);
        tabs->addTab(options, albums_label);
        options->setColumnWidth(0, appearance::scaled(service.settings, 175));
        options->setColumnWidth(1, appearance::scaled(service.settings, 302));
        tabs->addTab(dates, dates_label);
        layout->addWidget(tabs, 1);
        note = label({}, "muted");
        layout->addWidget(note);
        details = new QPlainTextEdit;
        details->setObjectName("album_details");
        details->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Selected album or photo details"));
        details->setReadOnly(true);
        details->setTabChangesFocus(true);
        details->setFixedHeight(appearance::scaled(service.settings, 134));
        layout->addWidget(details);
        outer->addWidget(ui_helpers::scroll(contents), 1);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
        buttons->button(QDialogButtonBox::Cancel)->setText(QCoreApplication::translate("Fora.Deck", "Cancel"));
        accept_album = buttons->addButton(QCoreApplication::translate("Fora.Deck", "Confirm and use album"),
                                          QDialogButtonBox::AcceptRole);
        accept_album->setObjectName("album_apply");
        accept_album->setProperty("primary", true);
        buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
        outer->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(buttons, &QDialogButtonBox::accepted, this, [this] {
            const auto row = options->currentRow();
            if (!accept_album->isEnabled() || row < 0 || row >= selected.size() || !still_allowed())
                return;
            const auto &item = selected.at(row);
            this->chosen(item.source, item.destination);
            accept();
        });
        connect(year, &QComboBox::currentIndexChanged, this, &AlbumDialog::show_options);
        connect(tabs, &QTabWidget::currentChanged, this, [this](int tab) {
            note->setVisible(tab == 0);
            if (tab == 1 && dates->currentRow() < 0 && dates->rowCount())
                dates->selectRow(0);
            update_selection();
        });
        for (auto *table : {options, dates})
            connect(table, &QTableWidget::currentCellChanged, this, &AlbumDialog::update_selection);
        connect(use_ocr, &QPushButton::clicked, this, [this] { start(true); });
        connect(&worker, &QFutureWatcher<assessment>::finished, this, &AlbumDialog::completed);
        connect(&service, &DesktopService::profile_state_changed, this, &AlbumDialog::update_selection);
        connect(service.files, &FileManager::content_status_changed, this, [this] {
            if (!still_allowed())
                reject();
        });
        start(false);
    }

    ~AlbumDialog() override { cancelled->store(true); }
};
}

void choose_photo_album(DesktopService &service, QWidget *parent, archive::report comparison, on_choice chosen) {
    auto *dialog = new AlbumDialog(service, parent, std::move(comparison), std::move(chosen));
    dialog->open();
}
