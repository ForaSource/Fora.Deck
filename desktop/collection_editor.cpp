#include <algorithm>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QHeaderView>
#include <QLineEdit>
#include <QListWidget>
#include <QSignalBlocker>
#include <QStylePainter>
#include <QTreeWidget>

#include "ContentModels.h"
#include "ContentWorker.h"
#include "DesktopService.h"
#include "FileQuery.h"
#include "NotificationBanner.h"
#include "organizer_view.h"
#include "PathHelpers.h"
#include "SearchTools.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;
constexpr int preview_count = 30;

// Keep the last folder name visible without abbreviating the location in the popup or to screen readers.
class FolderChoice final : public QComboBox {
protected:
    void paintEvent(QPaintEvent *) override {
        QStyleOptionComboBox options;
        initStyleOption(&options);
        const auto bounds = style()->subControlRect(QStyle::CC_ComboBox, &options, QStyle::SC_ComboBoxEditField, this);
        options.currentText =
            fontMetrics().elidedText(options.currentText, Qt::ElideMiddle, qMax(0, bounds.width() - 6));
        QStylePainter painter(this);
        painter.drawComplexControl(QStyle::CC_ComboBox, options);
        painter.drawControl(QStyle::CE_ComboBoxLabel, options);
    }
};

class CollectionEditor final : public QDialog {
    Q_DECLARE_TR_FUNCTIONS(CollectionEditor)
    DesktopService &service;
    const saved_filter original;
    saved_filter record;
    QString initial_query;
    QLineEdit *title = new QLineEdit;
    QLineEdit *query = new QLineEdit;
    QComboBox *source = new QComboBox;
    QComboBox *folder = new FolderChoice;
    QLineEdit *formats = new QLineEdit;
    QCheckBox *pictures = new QCheckBox(tr("Photo album"));
    QCheckBox *favorites = new QCheckBox(tr("Favorites only"));
    QCheckBox *paused = new QCheckBox(tr("Pause this rule"));
    QLabel *model_status = label({}, "caption");
    QTreeWidget *preview = new QTreeWidget;
    QLabel *status = label({}, "caption");
    QListWidget *excluded = new QListWidget;
    QPushButton *restore = button(tr("Include again"));
    QDialogButtonBox *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    NotificationBanner *notice;
    QTimer delay;
    std::shared_ptr<std::atomic<quint64>> revision = std::make_shared<std::atomic<quint64>>(0);
    quint64 saving = 0;

    void queue_preview() {
        ++*revision;
        preview->clear();
        delay.start();
        const auto target = file_source(*source);
        const bool visual = target == file_search_target::photos || target == file_search_target::everywhere ||
                            target == file_search_target::content;
        model_status->setVisible(pictures->isChecked() && visual);
        if (pictures->isChecked() && visual) {
            const bool available = service.files->content_available() && ContentWorker::available() &&
                                   service.files->analysis_scope().features.photos &&
                                   service.files->models()->installed();
            model_status->setText(
                available ? tr("Search uses the installed visual model where available.")
                : target == file_search_target::everywhere
                    ? tr("Using names, tags and indexed text. No visual model is required.")
                    : tr("Choose Everywhere to search names, tags and indexed text without a visual model."));
        }
        status->setText(tr("Checking the current index…"));
    }

    void update_exclusions() {
        excluded->clear();
        auto paths = record.collection->excluded.values();
        paths.sort();
        for (const auto &path : std::as_const(paths)) {
            auto *item = new QListWidgetItem(QDir::toNativeSeparators(path), excluded);
            item->setData(Qt::UserRole, path);
            item->setToolTip(item->text().toHtmlEscaped());
        }
        excluded->setVisible(!paths.isEmpty());
        restore->setVisible(!paths.isEmpty());
        if (!paths.isEmpty())
            excluded->setCurrentRow(0);
    }

    void add_folder(const QString &path) {
        const auto key = normalized_path(path);
        if (folder->findData(key) != -1)
            return;
        const auto native = QDir::toNativeSeparators(path);
        folder->addItem(native, key);
        folder->setItemData(folder->count() - 1, native.toHtmlEscaped(), Qt::ToolTipRole);
    }

    void select_folder() {
        const auto directory =
            QFileDialog::getExistingDirectory(this, tr("Choose a subfolder"), folder->currentData().toString(),
                                              QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
        if (directory.isEmpty())
            return;
        const auto key = normalized_path(directory);
        const auto &roots = service.files->sources();
        if (normalized_path(QFileInfo(directory).canonicalFilePath()) != key ||
            std::ranges::none_of(roots, [&](const auto &root) {
                const auto prefix = normalized_path(root.root);
                return key == prefix || key.startsWith(prefix.endsWith('/') ? prefix : prefix + '/');
            })) {
            notice->show_message(tr("Choose a folder inside an existing search location."));
            return;
        }
        add_folder(directory);
        folder->setCurrentIndex(folder->findData(key));
    }

    bool read_rule() {
        record.name = title->text().trimmed();
        record.query = query->text().trimmed();
        record.section = favorites->isChecked() ? "favorites" : "library";
        auto &rule = *record.collection;
        rule.expressions = !original.collection || original.collection->expressions || record.query != initial_query;
        rule.target = file_source(*source);
        rule.folder = folder->currentData().toString();
        rule.pictures = pictures->isChecked();
        rule.paused = paused->isChecked();
        rule.extensions.clear();
        const auto tokens = formats->text().toLower().split(QRegularExpression("[,;\\s]+"), Qt::SkipEmptyParts);
        for (auto item : tokens) {
            if (item.startsWith('.'))
                item.remove(0, 1);
            rule.extensions.insert(item);
        }
        try {
            rule.serialize();
        } catch (const std::invalid_argument &) {
            status->setText(tr("Check the formats and exclusions. Use extensions such as PDF or DOCX."));
            return false;
        }
        if (!file_collection::valid_query(record.query)) {
            status->setText(tr("Use a search phrase or tags. Choose the folder in the location list."));
            return false;
        }
        if (rule.expressions) {
            const auto expression = search_query::parse_file_expression(record.query);
            if (!expression.valid()) {
                status->setText(expression.diagnostic());
                return false;
            }
        }
        return true;
    }

    void search() {
        if (!read_rule())
            return;
        if (!service.files->is_enabled()) {
            status->setText(tr("Connect a search folder to see a preview."));
            return;
        }
        // Preview the rule as if enabled, without resuming or otherwise modifying it.
        auto options = *record.collection;
        options.paused = false;
        const auto request = revision->load();
        service.files->search(
            record.query, request, this,
            [this](quint64 id, const QVector<file_match> &matches) {
                if (id != revision->load())
                    return;
                const QSignalBlocker blocker(preview);
                preview->clear();
                for (const auto &match : matches) {
                    if (preview->topLevelItemCount() == preview_count)
                        break;
                    const auto path = QDir::toNativeSeparators(match.path);
                    auto *item =
                        new QTreeWidgetItem(preview, {match.name, match.excerpt.isEmpty() ? path : match.excerpt});
                    item->setData(0, Qt::UserRole, normalized_path(match.path));
                    item->setCheckState(0, Qt::Checked);
                    item->setToolTip(0, path.toHtmlEscaped());
                    item->setToolTip(1, item->text(1).toHtmlEscaped());
                }
                status->setText(matches.isEmpty() ? service.empty_search_hint(record.collection->target, record.query)
                                : matches.size() > preview_count
                                    ? tr("First %1 matches. Uncheck a file to exclude it.").arg(preview_count)
                                    : tr("%1 matches. Uncheck a file to exclude it.").arg(matches.size()));
            },
            revision, service.catalog().file_usage, {}, favorites->isChecked(), preview_count + 1, options.sort_mode,
            options.target, {}, {}, options);
    }

    void save() {
        if (saving || service.profile_busy() || service.restart_required())
            return;
        if (!read_rule()) {
            notice->show_message(status->text());
            return;
        }
        if (record.name.isEmpty()) {
            notice->show_message(tr("Enter a name for this smart folder."));
            title->setFocus();
            return;
        }
        saving = original.id ? service.update_collection(original, record) : service.save_filter(record);
        if (saving)
            setEnabled(false);
    }

    void saved(const operation_result &result) {
        if (!saving || result.id != saving || result.state == operation_state::loading)
            return;
        saving = 0;
        setEnabled(true);
        if (result.state != operation_state::completed) {
            notice->show_message(result.error.user_message);
            return;
        }
        const auto &filters = service.catalog().filters;
        const auto item = original.id ? std::ranges::find(filters, original.id, &saved_filter::id)
                                      : std::ranges::find(filters, record.name, &saved_filter::name);
        if (item != filters.cend() && item->collection && !item->collection->paused && service.files->is_enabled())
            service.apply_filter(*item);
        accept();
    }

protected:
    void showEvent(QShowEvent *event) override {
        QDialog::showEvent(event);
        update_exclusions();
    }

public:
    CollectionEditor(DesktopService &owner, QWidget *parent, saved_filter initial)
        : QDialog(parent->window()), service(owner), original(initial), record(std::move(initial)),
          notice(new NotificationBanner(owner.settings)) {
        setObjectName("collection_editor");
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(record.id ? tr("Edit smart folder") : tr("Save smart folder"));
        ui_context context;
        context.settings = &owner.settings;
        prepare_dialog(this, context, {680, 720}, {395, 350});
        auto *outer = new QVBoxLayout(this);
        auto *contents = new QWidget;
        auto *body = settings_layout(contents, windowTitle());
        body->addWidget(
            label(tr("This is a live search. Originals stay in place and may appear in several folders."), "muted"));
        if (!record.collection)
            record.collection.emplace();
        const auto &rule = *record.collection;
        title->setObjectName("collection_name");
        title->setMaxLength(128);
        title->setText(record.name);
        title->setAccessibleName(tr("Smart folder name"));
        title->setPlaceholderText(tr("Folder name, e.g. Order 452"));
        body->addWidget(title);
        if (!record.tag.isEmpty()) {
            const auto expression = search_query::parse_file_expression(record.query);
            if (rule.expressions && expression.valid() && expression.tree)
                record.query = expression.with_filter('#' + record.tag);
            else
                record.query += (record.query.isEmpty() ? QString{} : QStringLiteral(" ")) + '#' + record.tag;
            record.tag.clear();
        }
        query->setObjectName("collection_query");
        // Keep appended sidebar tags intact even when the original phrase is at the storage limit.
        query->setMaxLength(static_cast<int>(qMax(catalog_limits::text_length, record.query.size())));
        // Opening an older rule folds its sidebar tag into the displayed query. That is not a syntax change.
        initial_query = record.query.trimmed();
        query->setText(record.query);
        query->setAccessibleName(tr("Search phrase, date and tags"));
        query->setPlaceholderText(tr("Search phrase, date and tags"));
        auto *conditions = new AdaptiveToolbar;
        conditions->addWidget(query, 1);
        source->setObjectName("collection_source");
        source->setAccessibleName(tr("Search files by"));
        populate_file_sources(source);
        select_file_source(*source,
                           rule.target == file_search_target::recent ? file_search_target::everywhere : rule.target);
        conditions->addWidget(source);
        body->addLayout(conditions);
        body->addWidget(label(tr("Try invoice #work, PDF yesterday or an exact phrase in quotes."), "caption"));
        auto *locations = new AdaptiveToolbar;
        folder->setObjectName("collection_folder");
        folder->setAccessibleName(tr("Search location"));
        folder->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        folder->setMinimumContentsLength(12);
        connect(folder, &QComboBox::currentTextChanged, this,
                [this](const QString &text) { folder->setToolTip(text.toHtmlEscaped()); });
        folder->addItem(tr("All connected folders"), QString{});
        for (const auto &root : owner.files->sources())
            add_folder(root.root);
        if (!rule.folder.isEmpty()) {
            add_folder(rule.folder);
            folder->setCurrentIndex(folder->findData(rule.folder));
        }
        locations->addWidget(folder, 1);
        auto *browse = button(tr("Subfolder…"), "quiet", "folder");
        locations->addWidget(browse);
        formats->setObjectName("collection_formats");
        formats->setMaxLength(static_cast<int>(catalog_limits::text_length));
        formats->setPlaceholderText(tr("PDF, DOCX"));
        formats->setAccessibleName(tr("File extensions"));
        auto extensions = rule.extensions.values();
        extensions.sort();
        formats->setText(extensions.join(", "));
        locations->addWidget(formats, 1);
        body->addLayout(locations);
        auto *flags = new AdaptiveToolbar;
        pictures->setChecked(rule.pictures);
        pictures->setObjectName("collection_pictures");
        favorites->setChecked(record.section == "favorites");
        paused->setChecked(rule.paused);
        paused->setObjectName("collection_paused");
        flags->addWidget(pictures);
        flags->addWidget(favorites);
        flags->addWidget(paused);
        body->addLayout(flags);
        model_status->setObjectName("collection_model_status");
        body->addWidget(model_status);
        status->setObjectName("collection_preview_status");
        body->addWidget(status);
        preview->setObjectName("collection_preview");
        preview->setAccessibleName(tr("Preview"));
        preview->setHeaderLabels({tr("Include"), tr("Match or path")});
        preview->header()->setSectionResizeMode(QHeaderView::Stretch);
        preview->setRootIsDecorated(false);
        preview->setTextElideMode(Qt::ElideMiddle);
        preview->setMinimumHeight(appearance::scaled(service.settings, 150));
        body->addWidget(preview, 1);
        excluded->setObjectName("collection_excluded");
        excluded->setAccessibleName(tr("Excluded files"));
        excluded->setTextElideMode(Qt::ElideMiddle);
        excluded->setMaximumHeight(appearance::scaled(service.settings, 100));
        body->addWidget(excluded);
        body->addWidget(restore, 0, Qt::AlignLeft);
        scroll_search_form(contents);
        outer->addWidget(ui_helpers::scroll(contents), 1);
        outer->addWidget(notice);
        buttons->button(QDialogButtonBox::Cancel)->setText(QCoreApplication::translate("Fora.Deck", "Cancel"));
        buttons->button(QDialogButtonBox::Save)->setText(QCoreApplication::translate("Fora.Deck", "Save"));
        buttons->button(QDialogButtonBox::Save)->setProperty("primary", true);
        outer->addWidget(buttons);
        delay.setSingleShot(true);
        delay.setInterval(180);
        connect(&delay, &QTimer::timeout, this, &CollectionEditor::search);
        connect(&owner, &DesktopService::operation_changed, this, &CollectionEditor::saved);
        connect(&owner, &DesktopService::appearance_changed, notice, &NotificationBanner::refresh_appearance);
        connect(buttons, &QDialogButtonBox::accepted, this, &CollectionEditor::save);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(browse, &QPushButton::clicked, this, &CollectionEditor::select_folder);
        connect(preview, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem *item, int column) {
            if (column)
                return;
            const auto path = item->data(0, Qt::UserRole).toString();
            if (item->checkState(0) == Qt::Checked)
                record.collection->excluded.remove(path);
            else
                record.collection->excluded.insert(path);
            update_exclusions();
        });
        connect(restore, &QPushButton::clicked, this, [this] {
            if (auto *item = excluded->currentItem()) {
                record.collection->excluded.remove(item->data(Qt::UserRole).toString());
                update_exclusions();
                queue_preview();
            }
        });
        for (auto *edit : {query, formats})
            connect(edit, &QLineEdit::textChanged, this, &CollectionEditor::queue_preview);
        for (auto *combo : {source, folder})
            connect(combo, &QComboBox::currentIndexChanged, this, &CollectionEditor::queue_preview);
        for (auto *flag : {favorites, pictures})
            connect(flag, &QCheckBox::toggled, this, &CollectionEditor::queue_preview);
        connect(owner.files, &FileManager::index_refreshed, this, &CollectionEditor::queue_preview);
        connect(owner.files, &FileManager::configuration_changed, this, &CollectionEditor::queue_preview);
        connect(owner.files, &FileManager::content_index_changed, this, &CollectionEditor::queue_preview);
        connect(owner.files, &FileManager::metadata_changed, this, &CollectionEditor::queue_preview);
        queue_preview();
        title->setFocus();
        title->selectAll();
    }

    ~CollectionEditor() override { ++*revision; }
};
}

void edit_collection(DesktopService &service, QWidget *parent, saved_filter record) {
    if (service.profile_busy() || service.restart_required() || !parent)
        return;
    if (auto *dialog = parent->window()->findChild<QDialog *>("collection_editor")) {
        dialog->raise();
        dialog->activateWindow();
        return;
    }
    (new CollectionEditor(service, parent, std::move(record)))->open();
}

void save_current_search(DesktopService &service, QWidget *parent) {
    saved_filter draft;
    draft.query = service.saved_filter_query();
    draft.name = service.filter.text().simplified().left(128);
    draft.section = service.section() == "favorites" ? "favorites" : "library";
    draft.tag = service.tag();
    draft.collection = service.collection_options();
    draft.collection->target = service.file_target();
    draft.collection->sort_mode = qBound(0, service.settings.value("files/sort", 0).toInt(), 6);
    edit_collection(service, parent, draft);
}
