#include <algorithm>
#include <QDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QtConcurrent/QtConcurrentRun>
#include <QTreeWidget>

#include "attachments.h"
#include "DesktopService.h"
#include "document_checklist.h"
#include "document_review.h"
#include "DocumentReview.h"
#include "NotificationBanner.h"
#include "PathHelpers.h"
#include "search_preview.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;
using namespace document_review;

QString checklist_path(const QString &path, const QString &name) {
    // The Windows index keeps the original filename separately from the case-folded path used for actions.
    const auto leaf = QFileInfo(path).fileName();
    if (leaf != name && leaf.compare(name, path_case_sensitivity) == 0)
        return QDir::toNativeSeparators(path.chopped(leaf.size()) + name);
    return QDir::toNativeSeparators(path);
}

class DocumentChecklist final : public QDialog {
    Q_DECLARE_TR_FUNCTIONS(DocumentChecklist)
    DesktopService &service;
    QPlainTextEdit *input = new QPlainTextEdit;
    QPushButton *check = button(tr("Check list"), "primary", "search");
    QPushButton *review = button(tr("Attachments"), "quiet", "copy");
    QPushButton *add = button(tr("Add selected file"), "primary", "add");
    QPushButton *preview = button(tr("Preview"));
    QPushButton *link = button(tr("Related documents"));
    QLabel *instructions =
        label(tr("Paste one file name, document type or reference per line. A type alone gives candidates to review. "
                 "Only the local index is searched."),
              "muted");
    QLabel *summary = label({}, "muted");
    QLabel *scope = label({}, "caption");
    QLabel *evidence = label({}, "caption");
    QTreeWidget *rows = new QTreeWidget;
    NotificationBanner *notice;
    QVector<request> requests;
    QVector<document_review::result> results;
    std::shared_ptr<std::atomic<quint64>> revision = std::make_shared<std::atomic<quint64>>(0);
    bool checking = false;

    void update_scope() {
        const bool editing = !checking && results.isEmpty();
        instructions->setVisible(editing);
        input->setFixedHeight(editing
                                  ? appearance::scaled(service.settings, 105)
                                  : 3 * input->fontMetrics().lineSpacing() + appearance::scaled(service.settings, 16));
        const auto &files = *service.files;
        const auto area = files.analysis_scope();
        QStringList paths;
        for (const auto &folder : files.sources())
            paths.append(QDir::toNativeSeparators(folder.root));
        const auto checking_text = files.content_available() && area.features.documents;
        const auto checking_ocr = files.content_available() && area.features.ocr;
        QStringList sources{tr("Names")};
        if (checking_text)
            sources << tr("Document text");
        if (checking_ocr)
            sources << tr("Text in images");
        QStringList details{tr("Names"), paths.join('\n')};
        if (checking_text || checking_ocr) {
            details << sources.mid(1).join(", ");
            for (const auto &root : area.roots)
                details << QDir::toNativeSeparators(root);
        }
        scope->setText(tr("Checked sources · %1 · Folders · %2").arg(sources.join(", ")).arg(paths.size()) +
                       (partial_index(files) ? tr(" · Coverage is incomplete.") : QString{}));
        scope->setToolTip(details.join('\n').toHtmlEscaped());
        check->setEnabled(files.is_enabled() && !service.profile_busy() && !service.restart_required());
    }

    void reset() {
        ++*revision;
        checking = false;
        rows->clear();
        requests.clear();
        results.clear();
        check->setText(tr("Check list"));
        summary->clear();
        update_scope();
        selected();
    }

    std::optional<file_match> selected_file() const {
        auto *row = rows->currentItem();
        if (!row)
            return {};
        const auto index = rows->indexOfTopLevelItem(row->parent() ? row->parent() : row);
        if (index < 0 || index >= results.size())
            return {};
        const auto &choices = results.at(index).choices;
        if (!row->parent() && results.at(index).state() != status::found)
            return {};
        const auto option = row->parent() ? row->parent()->indexOfChild(row) : 0;
        if (option < 0 || option >= choices.size())
            return {};
        return choices.at(option).file;
    }

    std::optional<search_entry> selection() const {
        if (const auto file = selected_file())
            return search_results::file_entry(*file);
        return {};
    }

    void selected() {
        const auto entry = selection();
        add->setEnabled(entry && entry->is_file());
        preview->setEnabled(entry.has_value());
        preview->setText(entry && entry->reveal_only() ? QCoreApplication::translate("Fora.Deck", "Show in folder")
                                                       : tr("Preview"));
        link->setEnabled(entry && entry->is_file());
        if (entry)
            evidence->setText(
                (entry->excerpt.isEmpty() ? QString{} : entry->location_label + " · " + entry->excerpt + '\n') +
                checklist_path(entry->path, entry->title));
        else if (const auto *row = rows->currentItem(); row && row->childCount())
            evidence->setText(
                tr("Select a file below the request. Check the edition and the recipient before attaching."));
        else
            evidence->clear();
        evidence->setVisible(!evidence->text().isEmpty());
    }

    void finish_item(document_review::result answer) {
        const auto status_text = answer.state() == status::found     ? tr("Found")
                                 : answer.state() == status::options ? tr("Options available")
                                                                     : tr("Not found in the checked locations");
        auto *row = new QTreeWidgetItem(rows, {answer.item.text, status_text});
        row->setToolTip(0, answer.item.text.toHtmlEscaped());
        row->setToolTip(1, status_text);
        row->setData(0, Qt::UserRole, static_cast<int>(answer.state()));
        for (const auto &choice : std::as_const(answer.choices)) {
            const auto &file = choice.file;
            const auto detail = choice.name_match ? tr("Name match") : file.excerpt;
            auto *item = new QTreeWidgetItem(row, {file.name, detail});
            item->setToolTip(0, checklist_path(file.path, file.name).toHtmlEscaped());
            item->setToolTip(1, detail.toHtmlEscaped());
        }
        row->setExpanded(answer.choices.size() <= 4);
        results.append(std::move(answer));
        if (!rows->currentItem())
            rows->setCurrentItem(row);
        selected();
        next();
    }

    void compare_candidates(const request &item, QVector<file_match> names, indexed_matches contents, bool incomplete) {
        const auto expected = revision->load();
        const auto limited = incomplete || contents.limited || partial_index(*service.files);
        auto *watcher = new QFutureWatcher<document_review::result>(this);
        connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, expected] {
            watcher->deleteLater();
            if (revision->load() == expected)
                finish_item(watcher->result());
        });
        watcher->setFuture(QtConcurrent::run([item, names = std::move(names), contents = std::move(contents), limited] {
            return evaluate(item, names, contents.files, limited, contents.beginnings);
        }));
    }

    void next() {
        update_scope();
        if (requests.size() == results.size()) {
            checking = false;
            check->setText(tr("Check again"));
            const auto count = [this](status value) {
                return std::ranges::count(results, value, &document_review::result::state);
            };
            summary->setText(tr("Found · %1    Review · %2    Missing · %3")
                                 .arg(count(status::found))
                                 .arg(count(status::options))
                                 .arg(count(status::missing)) +
                             (std::ranges::any_of(results, &document_review::result::limited)
                                  ? tr(" · Some sources or results could not be checked.")
                                  : QString{}));
            return;
        }
        const auto item = requests.at(results.size());
        summary->setText(tr("Checking %1 of %2").arg(results.size() + 1).arg(requests.size()));
        const auto expected = revision->load();
        const bool incomplete = partial_index(*service.files, !item.file_name);
        // Keep only one request in the search queue so that an interactive query can run between items.
        const auto completed = [this, item, incomplete](quint64 id, QVector<file_match> names) {
            if (id != revision->load())
                return;
            if (item.file_name || !service.files->content_available()) {
                finish_item(evaluate(item, names, {}, incomplete || partial_index(*service.files, !item.file_name)));
                return;
            }
            search_reference(*service.files, item.key, this, revision, true, max_hits,
                             [this, item, names = std::move(names), incomplete](indexed_matches contents) mutable {
                                 compare_candidates(item, std::move(names), std::move(contents), incomplete);
                             });
        };
        if (item.file_name)
            service.files->search_exact_name(item.key, expected, this, completed, revision,
                                             service.catalog().file_usage, max_hits);
        else
            service.files->search(name_query(item.key), expected, this, completed, revision,
                                  service.catalog().file_usage, {}, false, max_hits, 0, file_search_target::names);
    }

    void start() {
        if (checking) {
            reset();
            return;
        }
        reset();
        const auto lines = split_list(input->toPlainText());
        if (lines.isEmpty() || lines.size() > max_requests) {
            notice->show_message(tr("Enter between 1 and %1 requests, one per line.").arg(max_requests));
            return;
        }
        for (const auto &line : lines) {
            const auto item = parse(line);
            if (item.key.isEmpty() || line.size() > 256 || item.key.contains('"') || search_query::is_path(item.key)) {
                notice->show_message(
                    tr("Check line %1. Use a short file name, document type or reference.").arg(requests.size() + 1));
                return;
            }
            requests.append(item);
        }
        checking = true;
        check->setText(tr("Cancel"));
        next();
    }

public:
    DocumentChecklist(DesktopService &owner, QWidget *parent)
        : QDialog(parent->window()), service(owner), notice(new NotificationBanner(owner.settings)) {
        setObjectName("document_checklist");
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(tr("Check a document list"));
        ui_context context;
        context.settings = &owner.settings;
        prepare_dialog(this, context, {790, 710}, {410, 380});
        auto *outer = new QVBoxLayout(this);
        auto *contents = new QWidget;
        auto *body = settings_layout(contents, windowTitle());
        body->addWidget(instructions);
        input->setObjectName("checklist_input");
        input->setPlaceholderText(tr("Invoice 452\nContract 831\napproved terms.pdf"));
        input->setAccessibleName(tr("Requested documents"));
        input->setToolTip(tr("Order 452: contract, invoice and certificate"));
        input->setTabChangesFocus(true);
        body->addWidget(input);
        body->addWidget(scope);
        check->setObjectName("checklist_search");
        summary->setObjectName("checklist_summary");
        auto *commands = new AdaptiveToolbar;
        commands->addWidget(check);
        commands->addWidget(summary, 1);
        body->addLayout(commands);
        rows->setObjectName("checklist_results");
        rows->setHeaderLabels({tr("Request and file"), tr("Status and evidence")});
        rows->header()->setSectionResizeMode(QHeaderView::Stretch);
        rows->setTextElideMode(Qt::ElideMiddle);
        rows->setAccessibleName(tr("Matching documents"));
        rows->setMinimumHeight(appearance::scaled(service.settings, 165));
        body->addWidget(rows, 1);
        evidence->setObjectName("checklist_evidence");
        evidence->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        body->addWidget(evidence);
        add->setObjectName("checklist_attach");
        review->setObjectName("checklist_attachments");
        link->setObjectName("checklist_related");
        connect(link, &QPushButton::clicked, this, [this] {
            if (const auto selected = selected_file())
                related_documents(service, this, *selected);
        });
        outer->addWidget(ui_helpers::scroll(contents), 1);
        outer->addWidget(notice);
        auto *close = button(tr("Close"), "quiet");
        settings_actions(outer, {preview, add, link, review, close});
        connect(&owner, &DesktopService::appearance_changed, notice, &NotificationBanner::refresh_appearance);
        connect(close, &QPushButton::clicked, this, &QDialog::accept);
        connect(input, &QPlainTextEdit::textChanged, this, &DocumentChecklist::reset);
        connect(check, &QPushButton::clicked, this, &DocumentChecklist::start);
        connect(rows, &QTreeWidget::currentItemChanged, this, &DocumentChecklist::selected);
        connect(preview, &QPushButton::clicked, this, [this] {
            if (const auto file = selection(); file && file->reveal_only())
                search_results::reveal_name(service, *file);
            else if (file)
                search_preview::open(service, *file, this);
        });
        connect(add, &QPushButton::clicked, this, [this] {
            if (const auto file = selection()) {
                if (!search_preview::current(service, *file, false))
                    notice->show_message(tr("This file changed or is unavailable. Check the list again."));
                else if (service.attachments->add(file->path))
                    notice->show_message(tr("Added to attachments · %1").arg(service.attachments->size()));
            }
        });
        connect(review, &QPushButton::clicked, this, [this] { service.attachments->show(this); });
        connect(owner.attachments, &AttachmentSet::problem, notice,
                [this](const QString &message) { notice->show_message(message); });
        connect(owner.files, &FileManager::configuration_changed, this, &DocumentChecklist::reset);
        const auto invalidate = [this] {
            if (checking || !results.isEmpty()) {
                reset();
                summary->setText(tr("The index changed. Check the list again."));
            } else
                update_scope();
        };
        connect(owner.files, &FileManager::changed, this, invalidate);
        connect(owner.files, &FileManager::content_index_changed, this, invalidate);
        connect(&owner, &DesktopService::profile_state_changed, this, [this] {
            if (service.restart_required())
                reject();
            else
                update_scope();
        });
        reset();
        input->setFocus();
    }
    ~DocumentChecklist() override { ++*revision; }
};
}

void check_documents(DesktopService &service, QWidget *parent) {
    if (!parent || service.profile_busy() || service.restart_required())
        return;
    if (auto *existing = parent->window()->findChild<QDialog *>("document_checklist")) {
        existing->raise();
        existing->activateWindow();
        return;
    }
    (new DocumentChecklist(service, parent))->open();
}
