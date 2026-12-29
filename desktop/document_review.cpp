#include <algorithm>
#include <limits>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QtConcurrent/QtConcurrentRun>
#include <QTreeWidget>

#include "Archive.h"
#include "ArchiveStorage.h"
#include "attachments.h"
#include "DesktopService.h"
#include "document_review.h"
#include "DocumentReview.h"
#include "NotificationBanner.h"
#include "PathHelpers.h"
#include "search_preview.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;
using namespace document_review;
constexpr int search_limit = 150;
constexpr int document_limit = 300;

class DocumentReviewDialog final : public QDialog {
    Q_DECLARE_TR_FUNCTIONS(DocumentReviewDialog)
    DesktopService &service;
    std::optional<file_match> source;
    std::optional<reviewed_document> original;
    QVector<reviewed_document> records;
    QHash<QString, file_match> hits;
    QString selected_key;
    QList<QPair<QString, file_search_target>> queries;
    std::shared_ptr<std::atomic<quint64>> revision = std::make_shared<std::atomic<quint64>>(0);
    archive::folder reference;
    QStringList protected_folders;
    QVector<workspace_record> workspaces;
    QTreeWidget *list = new QTreeWidget;
    QLabel *scope = label({}, "muted");
    QLabel *state = label({}, "caption");
    QLabel *evidence = label({});
    QLabel *suggestion = label({}, "muted");
    QLabel *location = label({}, "caption");
    NotificationBanner *notice;
    QPushButton *refresh = button(tr("Refresh"), "quiet", "refresh");
    QPushButton *compare = button(tr("Check archive copies…"), "quiet", "database");
    QPushButton *preview = button(tr("Preview"), "primary");
    QPushButton *link = button(tr("Related documents"));
    QPushButton *attach = button(tr("Add to attachments"));
    QPushButton *archive_page = button(tr("Backup and restore"), "quiet");
    QSpinBox *year = new QSpinBox;
    QPushButton *correct = button(tr("Set year"));
    QPushButton *reset = button(tr("Use detected year"), "quiet");
    QTimer monitor;
    bool limited = false;
    bool loading = false;

    QString edition_label(edition version) const {
        switch (version) {
        case edition::draft:
            return tr("Draft");
        case edition::corrected:
            return tr("Revised");
        case edition::final:
            return tr("Final");
        case edition::signed_document:
            return tr("Signed");
        case edition::unknown:
            return tr("Unclear");
        }
        return {};
    }

    QString type_label(kind type) const {
        switch (type) {
        case kind::contract:
            return tr("Contract");
        case kind::invoice:
            return tr("Invoice");
        case kind::acceptance:
            return tr("Certificate");
        case kind::order:
            return tr("Order");
        case kind::report:
            return tr("Report");
        case kind::other:
            return tr("Other");
        }
        return {};
    }

    QString peer_label(const reviewed_document &document) const {
        if (original) {
            switch (relate(original->info, document.info)) {
            case relationship::related:
                return tr("Same reference and party");
            case relationship::possible:
                return tr("Check the details");
            case relationship::revision:
                return tr("Another edition");
            case relationship::unrelated:
                return {};
            }
        }
        switch (document.copy.state) {
        case copy_status::unchecked:
            return tr("Not checked");
        case copy_status::not_found:
            return tr("No exact copy found");
        case copy_status::exact:
            switch (document.copy.drives) {
            case archive::placement::same_volume:
                return tr("Exact · same volume");
            case archive::placement::same_drive:
                return tr("Exact · same drive");
            case archive::placement::different_drives:
                return tr("Exact · separate drive");
            case archive::placement::unknown:
                return tr("Exact · drive unknown");
            }
        }
        return {};
    }

    int selected_index() const {
        if (const auto *row = list->currentItem()) {
            const auto data = row->data(0, Qt::UserRole);
            if (data.isValid() && data.toInt() >= 0 && data.toInt() < records.size())
                return data.toInt();
        }
        return -1;
    }

    void update_actions() {
        const auto index = selected_index();
        const bool available =
            !loading && !service.profile_busy() && !service.restart_required() && service.files->is_enabled();
        const bool selected = index >= 0 && available;
        refresh->setEnabled(loading || available);
        refresh->setText(loading ? tr("Cancel") : tr("Refresh"));
        compare->setEnabled(available && !records.isEmpty() && reference.valid());
        compare->setToolTip(reference.valid()
                                ? QDir::toNativeSeparators(reference.path).toHtmlEscaped()
                                : tr("Choose a folder with copies in Backup and restore → Folder protection."));
        for (auto *action : {preview, attach, correct, reset, link})
            action->setEnabled(selected);
        year->setEnabled(selected);
        if (!selected) {
            evidence->clear();
            location->clear();
            suggestion->clear();
            return;
        }
        const auto &document = records.at(index);
        const auto &file = document.file;
        const auto &details = document.info;
        const auto &reporting = details.reporting;
        const auto local = [](qint64 timestamp) {
            return QLocale().toString(QDateTime::fromMSecsSinceEpoch(timestamp), QLocale::ShortFormat);
        };
        auto path = QDir::toNativeSeparators(file.path);
        QStringList flags;
        if (file.modified)
            flags << tr("Modified %1").arg(local(file.modified));
        flags << (file.last_used > 0 && file.last_used <= std::numeric_limits<qint64>::max() / 1000
                      ? tr("Opened via Fora.Deck %1").arg(local(file.last_used * 1000))
                      : tr("No known opening"));
        if (file.favorite)
            flags << tr("Favorite");
        if (!document.workspaces.isEmpty())
            flags << tr("Used in %1").arg(document.workspaces.join(", "));
        if (!document.indexed)
            flags << tr("Name only");
        if (document.protected_location)
            flags << tr("Protected folder");
        if (document.copy.checked.isValid())
            flags
                << tr("Checked %1").arg(QLocale().toString(document.copy.checked.toLocalTime(), QLocale::ShortFormat));
        if (!document.copy.peer.isEmpty())
            path += '\n' + tr("Copy · %1").arg(QDir::toNativeSeparators(document.copy.peer));
        location->setText(path + '\n' + flags.join(" · "));
        if (original) {
            QString reference_number;
            QString quote;
            const auto relation = relate(original->info, details, &reference_number, &quote);
            evidence->setText(tr("Reference %1 · %2\n%3")
                                  .arg(reference_number,
                                       details.party.isEmpty() ? tr("Party not identified") : details.party, quote));
            suggestion->setText(relation == relationship::possible
                                    ? tr("The party is missing or the document details differ. Verify the originals.")
                                    : tr("Check the edition and signature in the original."));
            return;
        }
        year->setValue(reporting.year ? reporting.year : QDate::currentDate().year());
        reset->setEnabled(reporting.corrected);
        link->setEnabled(!details.references.isEmpty());
        const auto reason = reporting.evidence.isEmpty() ? tr("No reliable reporting period was found.")
                            : reporting.conflict         ? tr("Conflicting periods · %1").arg(reporting.evidence)
                            : reporting.from_name        ? tr("File name · %1").arg(reporting.evidence)
                                                         : tr("Text · %1").arg(reporting.evidence);
        evidence->setText(reporting.corrected ? tr("Your correction · %1\n%2").arg(reporting.year).arg(reason)
                                              : reason);
        if (document.copy.partial)
            suggestion->setText(
                tr("Archive check incomplete. Keep the original until the entire archive can be checked."));
        else if (!limited && document.review_extra_copy(QDate::currentDate().year()))
            suggestion->setText(tr("Review this extra draft in Downloads. A byte-for-byte copy was checked on another "
                                   "drive. Use My files → Drives to review cleanup."));
        else if (document.copy.state == copy_status::not_found)
            suggestion->setText(tr("Check retention requirements. Consider archiving this file."));
        else if (document.copy.state == copy_status::unchecked)
            suggestion->setText(tr("Check the archive before deciding what to keep."));
        else
            suggestion->setText(tr("Keep the original. A matching copy does not establish a retention period."));
    }

    void populate(int selected = -1) {
        const QSignalBlocker blocker(list);
        list->clear();
        QTreeWidgetItem *current = nullptr;
        QMap<QString, QList<int>> groups;
        for (int i = 0; i < records.size(); ++i) {
            const auto &info = records.at(i).info;
            const auto key = original ? type_label(info.type)
                                      : QString::number(info.reporting.year) + '\n' + info.group_name + '\n' +
                                            info.party_identities.join('\n');
            groups[key].append(i);
        }
        for (auto group = groups.cbegin(); group != groups.cend(); ++group) {
            QTreeWidgetItem *header = nullptr;
            if (group->size() > 1) {
                const auto &info = records.at(group->first()).info;
                const auto text = original ? group.key() : info.group_name;
                header = new QTreeWidgetItem(list, {text + " · " + QString::number(group->size())});
                header->setFirstColumnSpanned(true);
                header->setFlags(header->flags() & ~Qt::ItemIsSelectable);
                header->setExpanded(true);
            }
            for (const int index : *group) {
                const auto &document = records.at(index);
                const auto &info = document.info;
                auto *row = header ? new QTreeWidgetItem(header) : new QTreeWidgetItem(list);
                row->setData(0, Qt::UserRole, index);
                row->setText(0, document.file.name);
                row->setToolTip(0, QDir::toNativeSeparators(document.file.path).toHtmlEscaped());
                row->setText(1, original              ? type_label(info.type)
                                : info.reporting.year ? QString::number(info.reporting.year)
                                                      : QStringLiteral("—"));
                row->setText(2, edition_label(info.version));
                row->setText(3, peer_label(document));
                row->setToolTip(3, row->text(3));
                if (!current || selected == index)
                    current = row;
            }
        }
        list->setCurrentItem(current);
        loading = false;
        state->setText((records.isEmpty() ? tr("No matches in the checked locations.")
                                          : tr("Documents · %1").arg(records.size())) +
                       (limited ? tr(" · Partial results. Check the index or narrow the search.") : QString{}));
        update_actions();
    }

    void describe_scope() {
        scope->setText(source ? tr("Look for the same document reference, type and party in indexed files.")
                              : tr("Periods come from headings and file names. A comparison year or modification date "
                                   "does not establish a reporting period."));
    }

    void cancel_check() {
        ++*revision;
        loading = false;
        monitor.stop();
        hits.clear();
        selected_key.clear();
        queries.clear();
        records.clear();
        list->clear();
        original.reset();
        describe_scope();
        update_actions();
        state->setText(tr("Check again to see current results."));
    }

    bool current_settings() const {
        return reference == archive::reference_location(service.settings) &&
               protected_folders == archive::cleanup_exclusions(service.settings) &&
               workspaces == service.catalog().workspaces;
    }

    void load_details(QVector<file_match> files, bool first) {
        const auto request = revision->load();
        auto *watcher = new QFutureWatcher<QVector<reviewed_document>>(this);
        connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, request, first] {
            watcher->deleteLater();
            if (request != revision->load())
                return;
            auto checked = watcher->result();
            if (first) {
                if (checked.isEmpty() || checked.front().info.references.isEmpty()) {
                    cancel_check();
                    state->setText(tr("No document number found. Use an indexed document with a reference in the "
                                      "heading or file name."));
                    return;
                }
                original = checked.front();
                const auto &info = original->info;
                QStringList numbers;
                for (const auto &reference : info.references)
                    if (!numbers.contains(reference.number))
                        numbers.append(reference.number);
                scope->setText(
                    tr("Selected · %1\nReferences · %2   %3").arg(original->file.name, numbers.join(", "), info.party));
                limited |= numbers.size() > 10;
                for (const auto &number : numbers.first(qMin(qsizetype(10), numbers.size())))
                    queue_search(number, true);
                next();
                return;
            }
            limited |= checked.size() < hits.size();
            int selected = -1;
            for (auto &document : checked) {
                const auto &file = document.file;
                if (original) {
                    if (normalized_path(file.path) == normalized_path(original->file.path) ||
                        relate(original->info, document.info) == relationship::unrelated)
                        continue;
                } else if (document.info.type != kind::report) {
                    continue;
                }
                const auto key = correction_key(file);
                if (key == selected_key)
                    selected = int(records.size());
                const auto correction = service.settings.value(key).toInt();
                if (correction >= 1900 && correction <= 2099) {
                    document.info.reporting.year = correction;
                    document.info.reporting.corrected = true;
                }
                records.append(std::move(document));
            }
            hits.clear();
            selected_key.clear();
            populate(selected);
        });
        auto area = service.files->analysis_scope();
        if (!service.files->content_available())
            area.roots.clear();
        watcher->setFuture(QtConcurrent::run(
            [files = std::move(files), area, folders = protected_folders, request, generation = revision,
             workspaces = workspaces, downloads = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)] {
                return inspect(files, area, workspaces, folders, downloads,
                               {[generation, request] { return generation->load() != request; }, {}});
            }));
    }

    void queue_search(const QString &term, bool exact) {
        queries.append({exact ? name_query(term) : term, file_search_target::names});
        if (service.files->content_available() && service.files->analysis_scope().features.documents)
            queries.append({term, file_search_target::documents});
    }

    void next() {
        if (queries.isEmpty() || hits.size() >= document_limit) {
            limited |= !queries.isEmpty() || partial_index(*service.files);
            load_details(hits.values(), false);
            return;
        }
        const auto [query, target] = queries.takeFirst();
        const auto collect = [this](quint64 expected, const QVector<file_match> &matches) {
            if (expected != revision->load())
                return;
            limited |= matches.size() >= search_limit;
            for (const auto &file : matches) {
                if (hits.size() >= document_limit) {
                    limited = true;
                    break;
                }
                if (!file.available) {
                    limited = true;
                    continue;
                }
                if (file.speech_ms >= 0)
                    continue;
                if (!hits.contains(file.path) || !file.excerpt.isEmpty())
                    hits.insert(file.path, file);
            }
            next();
        };
        if (source && target == file_search_target::documents) {
            search_reference(*service.files, query, this, revision, false, search_limit,
                             [this, collect, expected = revision->load()](indexed_matches matches) {
                                 limited |= matches.limited;
                                 for (auto &file : matches.files) {
                                     const auto history = service.catalog().file_usage.value(file.path);
                                     file.last_used = history.last_used;
                                     file.use_count = history.count;
                                 }
                                 collect(expected, matches.files);
                             });
            return;
        }
        service.files->search(query, revision->load(), this, collect, revision, service.catalog().file_usage, {}, false,
                              search_limit, 0, target);
    }

    void start() {
        if (loading) {
            cancel_check();
            return;
        }
        // Resetting a correction can reorder the groups. Restore the same document revision.
        const auto selected = selected_index();
        const auto previous = selected < 0 ? QString{} : correction_key(records.at(selected).file);
        cancel_check();
        if (!service.files->is_enabled() || service.profile_busy() || service.restart_required())
            return;
        selected_key = previous;
        reference = archive::reference_location(service.settings);
        protected_folders = archive::cleanup_exclusions(service.settings);
        workspaces = service.catalog().workspaces;
        limited = partial_index(*service.files);
        loading = true;
        update_actions();
        state->setText(tr("Reviewing indexed documents…"));
        if (source) {
            load_details({*source}, true);
            return;
        }
        for (const auto &word : {"отчёт", "отчет", "report"})
            queue_search(word, false);
        next();
    }

    void set_year(bool use_automatic) {
        const auto index = selected_index();
        if (index < 0 || service.profile_busy() || service.restart_required())
            return;
        const auto &file = records.at(index).file;
        if (!search_preview::current(service, search_results::file_entry(file), false)) {
            notice->show_message(tr("This file changed or is unavailable. Check again."));
            return;
        }
        const auto key = correction_key(file);
        if (use_automatic)
            service.settings.remove(key);
        else
            service.settings.setValue(key, year->value());
        service.settings.sync();
        if (service.settings.status() != QSettings::NoError) {
            notice->show_message(tr("Could not save your correction."));
            return;
        }
        if (use_automatic)
            start();
        else {
            auto &date = records[index].info.reporting;
            date.year = year->value();
            date.corrected = true;
            populate(index);
        }
    }

    void compare_now() {
        if (loading || records.isEmpty() || !reference.valid() || service.profile_busy() || service.restart_required())
            return;
        if (!current_settings()) {
            cancel_check();
            return;
        }
        loading = true;
        monitor.stop();
        update_actions();
        state->setText(tr("Checking the selected archive…"));
        const auto request = ++*revision;
        auto *watcher = new QFutureWatcher<QVector<copy_evidence>>(this);
        connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, request] {
            watcher->deleteLater();
            if (request != revision->load())
                return;
            if (!current_settings()) {
                cancel_check();
                return;
            }
            const auto checked = watcher->result();
            for (qsizetype i = 0; i < records.size(); ++i)
                records[i].copy = checked.value(i);
            populate(selected_index());
            monitor.start();
        });
        watcher->setFuture(QtConcurrent::run([documents = records, target = reference, generation = revision, request] {
            return check_copies(documents, target,
                                {[generation, request] { return generation->load() != request; }, {}});
        }));
    }

    void request_comparison() {
        auto *dialog = new QDialog(this);
        dialog->setWindowTitle(tr("Check archive copies"));
        dialog->setObjectName("confirm_report_comparison");
        dialog->setProperty("foradeckPluginProtected", true);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        ui_context context;
        context.settings = &service.settings;
        prepare_dialog(dialog, context, {580, 420});
        auto *body = settings_layout(dialog, dialog->windowTitle());
        auto *text = label(tr("Read the listed reports and files of matching sizes in the folder with copies to verify "
                              "exact copies. Nothing will be written or removed.\n%1")
                               .arg(QDir::toNativeSeparators(reference.path)));
        text->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        body->addWidget(text);
        auto *paths = new QPlainTextEdit;
        paths->setReadOnly(true);
        paths->setAccessibleName(tr("Reports to check"));
        for (const auto &document : std::as_const(records))
            paths->appendPlainText(QDir::toNativeSeparators(document.file.path));
        body->addWidget(paths, 1);
        auto *controls = new QDialogButtonBox(QDialogButtonBox::Cancel);
        controls->button(QDialogButtonBox::Cancel)->setText(QCoreApplication::translate("Fora.Deck", "Cancel"));
        controls->addButton(tr("Compare files"), QDialogButtonBox::AcceptRole);
        body->addWidget(controls);
        connect(controls, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
        connect(controls, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
        connect(dialog, &QDialog::accepted, this, [this, expected = revision->load()] {
            if (expected == revision->load())
                compare_now();
        });
        dialog->open();
    }

    bool verifying = false;
    void verify_locations() {
        if (verifying || loading)
            return;
        if (!current_settings()) {
            cancel_check();
            return;
        }
        verifying = true;
        auto *watcher = new QFutureWatcher<QList<int>>(this);
        connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, expected = revision->load()] {
            watcher->deleteLater();
            verifying = false;
            if (expected != revision->load())
                return;
            const auto missing = watcher->result();
            if (missing.isEmpty())
                return;
            for (const auto index : missing)
                records[index].copy = {};
            populate(selected_index());
            state->setText(tr("A source or copy changed or disconnected. Verify again."));
        });
        watcher->setFuture(QtConcurrent::run([documents = records, target = reference, expected = revision->load(),
                                              generation = revision] {
            QList<int> missing;
            const auto connected = archive::available(target);
            for (int i = 0; i < documents.size() && expected == generation->load(); ++i) {
                const auto &document = documents.at(i);
                if (document.copy.state == copy_status::unchecked)
                    continue;
                if (!connected || (document.copy.state == copy_status::exact
                                       ? !current_copy(document, target)
                                       : archive::storage::inspect_file(document.file.path) != document.copy.original))
                    missing.append(i);
            }
            return missing;
        }));
    }

public:
    DocumentReviewDialog(DesktopService &owner, QWidget *parent, std::optional<file_match> selected)
        : QDialog(parent->window()), service(owner), source(std::move(selected)),
          notice(new NotificationBanner(owner.settings)) {
        setObjectName(source ? "related_documents" : "report_review");
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(source ? tr("Related documents") : tr("Review reports"));
        ui_context context;
        context.settings = &owner.settings;
        prepare_dialog(this, context, {860, 710}, {410, 360});
        auto *outer = new QVBoxLayout(this);
        auto *contents = new QWidget;
        auto *body = settings_layout(contents, windowTitle());
        scope->setObjectName("review_scope");
        describe_scope();
        body->addWidget(scope);
        state->setObjectName("review_state");
        auto *tools = new AdaptiveToolbar;
        tools->addWidget(state, 1);
        tools->addWidget(refresh);
        compare->setObjectName("check_report_copies");
        tools->addWidget(compare);
        compare->setVisible(!source);
        body->addLayout(tools);
        list->setObjectName("review_documents");
        list->setHeaderLabels(
            {tr("File"), source ? tr("Type") : tr("Year"), tr("Edition"), source ? tr("Link") : tr("Archive")});
        list->setAccessibleName(windowTitle());
        list->setTextElideMode(Qt::ElideMiddle);
        list->header()->setStretchLastSection(false);
        list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        list->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        list->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        list->header()->setSectionResizeMode(3, QHeaderView::Stretch);
        list->setMinimumHeight(appearance::scaled(service.settings, 155));
        body->addWidget(list, 1);
        evidence->setObjectName("report_evidence");
        for (auto *caption : {evidence, location}) {
            caption->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
            body->addWidget(caption);
        }
        auto *dates = new AdaptiveToolbar;
        year->setRange(1900, 2099);
        year->setObjectName("report_year");
        year->setAccessibleName(tr("Reporting year"));
        correct->setObjectName("correct_report_year");
        reset->setObjectName("reset_report_year");
        dates->addWidget(year);
        dates->addWidget(correct);
        dates->addWidget(reset);
        body->addLayout(dates);
        link->setObjectName("review_related");
        year->setVisible(!source);
        correct->setVisible(!source);
        reset->setVisible(!source);
        link->setVisible(!source);
        archive_page->setVisible(!source);
        suggestion->setObjectName("review_suggestion");
        body->addWidget(suggestion);
        settings_actions(body, {preview, attach, link, archive_page});
        outer->addWidget(ui_helpers::scroll(contents), 1);
        outer->addWidget(notice);
        auto *close = button(tr("Close"), "quiet");
        outer->addWidget(close, 0, Qt::AlignRight);
        connect(&owner, &DesktopService::appearance_changed, notice, &NotificationBanner::refresh_appearance);
        connect(close, &QPushButton::clicked, this, &QDialog::accept);
        connect(list, &QTreeWidget::currentItemChanged, this, &DocumentReviewDialog::update_actions);
        connect(refresh, &QPushButton::clicked, this, &DocumentReviewDialog::start);
        connect(compare, &QPushButton::clicked, this, &DocumentReviewDialog::request_comparison);
        connect(correct, &QPushButton::clicked, this, [this] { set_year(false); });
        connect(reset, &QPushButton::clicked, this, [this] { set_year(true); });
        connect(archive_page, &QPushButton::clicked, this, [this] {
            service.navigate("archive");
            accept();
        });
        connect(preview, &QPushButton::clicked, this, [this] {
            if (const auto index = selected_index(); index >= 0)
                search_preview::open(service, search_results::file_entry(records.at(index).file), this);
        });
        connect(attach, &QPushButton::clicked, this, [this] {
            if (const auto index = selected_index(); index >= 0) {
                const auto &file = records.at(index).file;
                if (!search_preview::current(service, search_results::file_entry(file), false))
                    notice->show_message(tr("This file changed or is unavailable. Check again."));
                else if (service.attachments->add(file.path))
                    notice->show_message(tr("Added to attachments · %1").arg(service.attachments->size()));
            }
        });
        connect(owner.attachments, &AttachmentSet::problem, notice,
                [this](const QString &message) { notice->show_message(message); });
        connect(link, &QPushButton::clicked, this, [this] {
            if (const auto index = selected_index(); index >= 0)
                related_documents(service, this, records.at(index).file);
        });
        connect(&owner, &DesktopService::profile_state_changed, this, [this] {
            if (service.restart_required())
                reject();
            else
                update_actions();
        });
        connect(owner.files, &FileManager::configuration_changed, this, &DocumentReviewDialog::cancel_check);
        connect(owner.files, &FileManager::changed, this, &DocumentReviewDialog::cancel_check);
        connect(owner.files, &FileManager::content_index_changed, this, &DocumentReviewDialog::cancel_check);
        connect(&owner, &DesktopService::catalog_changed, this, [this] {
            if (workspaces != service.catalog().workspaces)
                cancel_check();
        });
        monitor.setInterval(2500);
        connect(&monitor, &QTimer::timeout, this, &DocumentReviewDialog::verify_locations);
        QTimer::singleShot(0, this, &DocumentReviewDialog::start);
    }

    ~DocumentReviewDialog() override { ++*revision; }
};
}

void review_reports(DesktopService &service, QWidget *parent) {
    (new DocumentReviewDialog(service, parent, {}))->open();
}

void related_documents(DesktopService &service, QWidget *parent, const file_match &selected) {
    (new DocumentReviewDialog(service, parent, selected))->open();
}
