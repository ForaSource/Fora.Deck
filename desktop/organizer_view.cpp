#include <algorithm>
#include <QHeaderView>
#include <QStandardPaths>
#include <QTreeWidget>

#include "attachments.h"
#include "DesktopService.h"
#include "document_checklist.h"
#include "document_review.h"
#include "organizer_view.h"
#include "PathHelpers.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;
class OrganizerView final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(OrganizerView)
    DesktopService &service;
    QTreeWidget *folders = new QTreeWidget;
    QPushButton *reports = button(tr("Review reports"), "quiet", "file");
    QPushButton *checklist = button(tr("Check a list"), "quiet", "search");
    QPushButton *setup = button(tr("Connect a folder"), "primary", "folder");
    QPushButton *create = button(tr("New smart folder"), "primary", "add");
    QPushButton *album = button(tr("Photo album"), "quiet", "image");
    QPushButton *downloads = button(tr("Sort downloads"), "quiet", "download");
    QPushButton *attachments = button({}, "quiet", "copy");
    QPushButton *open = button(tr("Open"), nullptr, "folder");
    QPushButton *edit = button(tr("Edit"), "quiet", "edit");
    QPushButton *pause = button({});
    QPushButton *remove = button(tr("Remove"), "quiet", "trash");
    QLabel *empty = label(tr("Save a search such as “Order 452” to find new matches here."), "muted");
    QString downloads_folder;

    std::optional<saved_filter> selection() const {
        if (const auto *row = folders->currentItem()) {
            const auto &items = service.catalog().filters;
            const auto id = row->data(0, Qt::UserRole).toLongLong();
            const auto item = std::ranges::find(items, id, &saved_filter::id);
            if (item != items.cend() && item->collection)
                return *item;
        }
        return {};
    }

    void update_actions() {
        const auto record = selection();
        const bool available = service.is_ready() && !service.profile_busy() && !service.restart_required();
        const bool enabled = service.files->is_enabled();
        const bool active = record && !record->collection->paused;
        checklist->setEnabled(enabled && available);
        reports->setEnabled(enabled && available);
        setup->setVisible(!enabled);
        setup->setEnabled(available);
        create->setVisible(enabled);
        album->setVisible(enabled);
        create->setEnabled(enabled && available);
        album->setEnabled(enabled && available);
        downloads->setVisible(enabled && !downloads_folder.isEmpty());
        downloads->setEnabled(enabled && available);
        attachments->setEnabled(available);
        attachments->setText(tr("Attachments · %1").arg(service.attachments->size()));
        open->setEnabled(available && enabled && active);
        edit->setEnabled(available && record.has_value());
        remove->setEnabled(edit->isEnabled());
        pause->setEnabled(edit->isEnabled());
        pause->setText(active || !record ? tr("Pause") : tr("Resume"));
        const bool any = folders->topLevelItemCount() > 0;
        empty->setVisible(enabled && !any);
        folders->setVisible(any);
        for (auto *action : {open, edit, pause, remove})
            action->setVisible(any);
    }

    void update_sources() {
        downloads_folder.clear();
        const auto downloads_path = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
        if (!downloads_path.isEmpty()) {
            const auto key = normalized_path(downloads_path);
            for (const auto &folder : service.files->sources()) {
                const auto prefix = normalized_path(folder.root);
                if (folder.state != "unavailable" &&
                    (key == prefix || key.startsWith(prefix.endsWith('/') ? prefix : prefix + '/'))) {
                    downloads_folder = key;
                    break;
                }
            }
        }
        update_actions();
    }

    void refresh() {
        if (!isVisible())
            return;
        const auto record = selection();
        const QSignalBlocker blocker(folders);
        folders->clear();
        for (const auto &item : service.catalog().filters) {
            if (!item.collection)
                continue;
            const auto &rule = *item.collection;
            auto description = item.query;
            if (!item.tag.isEmpty())
                description += " #" + item.tag;
            if (!rule.extensions.isEmpty()) {
                auto formats = rule.extensions.values();
                formats.sort();
                if (!description.isEmpty())
                    description += " · ";
                description += formats.join(", ");
            }
            const auto scope =
                rule.folder.isEmpty() ? tr("All connected folders") : QDir::toNativeSeparators(rule.folder);
            const auto state = rule.paused                    ? tr("Paused")
                               : !service.files->is_enabled() ? tr("Search off")
                               : rule.pictures                ? tr("Album")
                                                              : tr("Live");
            auto *row = new QTreeWidgetItem(folders, {item.name, description.isEmpty() ? scope : description, state});
            row->setIcon(0, appearance::icon(rule.pictures ? "image" : "folder"));
            row->setData(0, Qt::UserRole, item.id);
            row->setToolTip(0, item.name.toHtmlEscaped());
            row->setToolTip(1, (description + '\n' + scope).trimmed().toHtmlEscaped());
            if (record && item.id == record->id)
                folders->setCurrentItem(row);
        }
        if (!folders->currentItem() && folders->topLevelItemCount())
            folders->setCurrentItem(folders->topLevelItem(0));
        update_sources();
    }

protected:
    void showEvent(QShowEvent *event) override {
        QWidget::showEvent(event);
        // Selecting a row can trigger a screen reader query for its native window.
        refresh();
    }

public:
    explicit OrganizerView(DesktopService &owner) : service(owner) {
        setObjectName("organizer");
        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(0, 0, 0, 0);
        root->setSpacing(12);
        checklist->setObjectName("check_document_list");
        reports->setObjectName("review_reports");
        root->addWidget(label(tr("These searches update automatically. Your files stay where they are."), "muted"));
        create->setObjectName("new_collection");
        album->setObjectName("new_album");
        downloads->setObjectName("downloads_rule");
        settings_actions(root, {setup, create, album, downloads});
        root->addWidget(empty);
        folders->setObjectName("collection_list");
        folders->setProperty("workspace_table", true);
        folders->setAccessibleName(tr("Smart folders"));
        folders->setHeaderLabels({tr("Name"), tr("Rule"), tr("Status")});
        folders->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        folders->header()->setSectionResizeMode(1, QHeaderView::Stretch);
        folders->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        folders->header()->setStretchLastSection(false);
        folders->setRootIsDecorated(false);
        folders->setTextElideMode(Qt::ElideMiddle);
        folders->setMinimumHeight(appearance::scaled(service.settings, 120));
        root->addWidget(folders);
        open->setObjectName("open_collection");
        edit->setObjectName("edit_collection");
        pause->setObjectName("pause_collection");
        settings_actions(root, {open, edit, pause, remove});
        settings_section(root, tr("Attachments and reports"));
        root->addWidget(
            label(tr("Collect files from several searches or check what is missing before sending."), "muted"));
        settings_actions(root, {checklist, attachments, reports});
        root->addStretch(1);
        connect(reports, &QPushButton::clicked, this, [this] { review_reports(service, this); });
        connect(checklist, &QPushButton::clicked, this, [this] { check_documents(service, this); });
        connect(setup, &QPushButton::clicked, this, [this] { service.setup_file_search(this); });
        connect(attachments, &QPushButton::clicked, this, [this] { service.attachments->show(this); });
        connect(create, &QPushButton::clicked, this, [this] { edit_collection(service, this, {}); });
        connect(album, &QPushButton::clicked, this, [this] {
            saved_filter record;
            record.collection.emplace().pictures = true;
            edit_collection(service, this, record);
        });
        connect(downloads, &QPushButton::clicked, this, [this] {
            saved_filter record;
            record.name = tr("Downloaded documents");
            record.collection.emplace().folder = downloads_folder;
            record.collection->extensions = {"pdf", "docx", "odt"};
            edit_collection(service, this, record);
        });
        connect(folders, &QTreeWidget::currentItemChanged, this, &OrganizerView::update_actions);
        connect(folders, &QTreeWidget::itemActivated, open, &QPushButton::click);
        connect(open, &QPushButton::clicked, this, [this] {
            if (const auto record = selection())
                service.apply_filter(*record);
        });
        connect(edit, &QPushButton::clicked, this, [this] {
            if (const auto record = selection())
                edit_collection(service, this, *record);
        });
        connect(pause, &QPushButton::clicked, this, [this] {
            if (const auto record = selection())
                service.set_collection_paused(record->id, !record->collection->paused);
        });
        connect(remove, &QPushButton::clicked, this, [this] {
            if (const auto record = selection();
                record && confirm(this, tr("Remove smart folder"),
                                  tr("Remove “%1”? The files will stay in place.").arg(record->name)))
                service.remove_collection(*record);
        });
        connect(&owner, &DesktopService::catalog_changed, this, &OrganizerView::refresh);
        connect(&owner, &DesktopService::profile_state_changed, this, &OrganizerView::update_actions);
        connect(owner.files, &FileManager::configuration_changed, this, &OrganizerView::refresh);
        connect(owner.files, &FileManager::index_refreshed, this, &OrganizerView::update_sources);
        connect(owner.attachments, &AttachmentSet::changed, this, &OrganizerView::update_actions);
    }
};
}

QWidget *organizer_view(DesktopService &service, QWidget *parent) {
    auto *page = new OrganizerView(service);
    auto *area = ui_helpers::scroll(page);
    area->setParent(parent);
    return area;
}
