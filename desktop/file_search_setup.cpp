#include <algorithm>
#include <memory>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QLineEdit>
#include <QPointer>
#include <QStandardPaths>
#include <QStorageInfo>

#include "ContentModels.h"
#include "ContentOcr.h"
#include "ContentSpeech.h"
#include "ContentVideo.h"
#include "ContentWorker.h"
#include "DesktopService.h"
#include "file_search_setup.h"
#include "FileQuery.h"
#include "NotificationBanner.h"
#include "PathHelpers.h"
#include "ProfileSettings.h"
#include "SearchOverlay.h"
#include "service_settings.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;

QStringList suggested_folders() {
    QStringList folders;
    const auto pictures = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    if (!pictures.isEmpty()) {
        for (const auto &name : {QStringLiteral("Screenshots"), QStringLiteral("Снимки экрана")}) {
            const auto path = QDir(pictures).filePath(name);
            if (QFileInfo(path).isDir())
                folders.append(path);
        }
    }
    const auto downloads = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (!downloads.isEmpty() && QFileInfo(downloads).isDir())
        folders.append(downloads);
    folders.removeDuplicates();
    return folders;
}

bool single_folder(const QSettings &settings) {
    const auto roots = settings.value("files/roots").toStringList();
    const auto content_roots = settings.value("content/roots").toStringList();
    return roots.size() == 1 && settings.value("files/mode") == "selected" &&
           settings.value("content/limited").toBool() && !settings.value("content/photos", true).toBool() &&
           !settings.value("content/video", true).toBool() && !settings.value("content/speech").toBool() &&
           (content_roots.isEmpty() || content_roots == roots);
}

QString recognition_error(const QString &query) {
    if (!content_ocr::engine_present())
        return QCoreApplication::translate("Fora.Deck", "No local OCR engine found.");
    const auto languages = content_ocr::languages();
    if (languages.isEmpty())
        return QCoreApplication::translate("Fora.Deck", "Install an English or Russian OCR language pack and restart.");
    // A folder tag, extension or calendar qualifier can use a different language from the image text.
    const auto phrase = FileManager::content_phrase(query);
    if (!languages.contains("ru") &&
        std::ranges::any_of(phrase, [](QChar c) { return c.script() == QChar::Script_Cyrillic; }))
        return QCoreApplication::translate(
            "Fora.Deck", "Russian text recognition is unavailable. Install the Russian language pack and restart.");
    if (!languages.contains("en") &&
        std::ranges::any_of(phrase, [](QChar c) { return c.script() == QChar::Script_Latin; }))
        return QCoreApplication::translate(
            "Fora.Deck", "English text recognition is unavailable. Install the English language pack and restart.");
    return {};
}
}

QString DesktopService::recognition_status(const QString &query) {
    if (const auto issue = recognition_error(query); !issue.isEmpty())
        return issue;
    const auto languages = content_ocr::languages();
    QStringList names;
    if (languages.contains("ru"))
        names.append(QCoreApplication::translate("Fora.Deck", "Russian"));
    if (languages.contains("en"))
        names.append(QCoreApplication::translate("Fora.Deck", "English"));
    return QCoreApplication::translate("Fora.Deck", "Available OCR languages · %1").arg(names.join(", "));
}

QString DesktopService::empty_search_hint(const file_search_target target, const QString &query) const {
    using enum file_search_target;
    if (!files->is_enabled())
        return QCoreApplication::translate("Fora.Deck", "Connect a folder to search files.");
    const auto area = files->analysis_scope();
    const auto &features = area.features;
    if (target == ocr && !features.ocr)
        return QCoreApplication::translate("Fora.Deck", "Text recognition in images is off.");
    if (target == ocr)
        if (const auto issue = recognition_error(query); !issue.isEmpty())
            return issue;
    if (target == documents && !features.documents)
        return QCoreApplication::translate("Fora.Deck", "Document text search is off.");
    if (target == photos || target == video) {
        if (target == photos ? !features.photos : !features.video)
            return QCoreApplication::translate("Fora.Deck", "This source is off in Smart search.");
        if (!ContentWorker::available())
            return QCoreApplication::translate("Fora.Deck", "This build has no image search runtime.");
        if (!files->models()->installed())
            return QCoreApplication::translate("Fora.Deck",
                                               "Photo and video descriptions need the optional visual model.");
        if (target == video && !content_video::available())
            return QCoreApplication::translate("Fora.Deck", "Video scene search needs FFmpeg.");
    }
    if (target == speech && !content_speech::available(features.speech_model))
        return QCoreApplication::translate("Fora.Deck",
                                           "Enable speech recognition with FFmpeg, whisper-cli and a local model.");
    if (files->indexing_names())
        return QCoreApplication::translate("Fora.Deck", "Checking folders. Results will update automatically.");
    const auto &sources = files->sources();
    if (sources.isEmpty() ||
        std::ranges::all_of(sources, [](const auto &source) { return source.state == "unavailable"; }))
        return QCoreApplication::translate("Fora.Deck",
                                           "No connected folder is available. Check the drive and exclusions.");
    if (target == recent)
        return QCoreApplication::translate("Fora.Deck", "No recent files in the visible folders.");
    const auto expression = search_query::parse_file_expression(query);
    if (target != names) {
        const auto wants_recording = expression.describes(search_query::file_field::video) ||
                                     expression.describes(search_query::file_field::audio);
        const auto wants_photo = expression.describes(search_query::file_field::picture);
        const auto wants_text = expression.describes(search_query::file_field::document);
        const bool has_description = wants_recording || wants_photo || wants_text;
        if (!files->content_available() && target == everywhere && has_description)
            return QCoreApplication::translate(
                "FileFilters",
                "Only file names were checked. Choose folders in Smart search to include their contents.");
        if (!files->content_available() && (target != everywhere || features.ocr))
            return files->content_status();
        if (files->content_available()) {
            if (area.roots.isEmpty())
                return QCoreApplication::translate("Fora.Deck", "No folder is connected for content search.");
            if (!files->content_error().isEmpty() || files->content_paused() || files->background_paused() ||
                files->analysis_progress().quota_reached || files->indexing_contents())
                return files->content_status();
            if (target == content || target == everywhere) {
                if (wants_recording && !content_speech::available(features.speech_model))
                    return QCoreApplication::translate(
                        "FileFilters",
                        "Spoken words have not been checked. Set up speech recognition in Smart search.");
                if (wants_text && !features.documents)
                    return QCoreApplication::translate("Fora.Deck", "Document text search is off.");
                if (wants_photo && (!features.photos || !ContentWorker::available() || !files->models()->installed()))
                    return QCoreApplication::translate(
                        "FileFilters", "Photo descriptions are unavailable. Check the image model in Smart search.");
            }
            if ((target == content || target == everywhere) && features.ocr && (!has_description || wants_photo))
                if (const auto issue = recognition_error(query); !issue.isEmpty())
                    return issue;
            if (files->analysis_progress().skipped > 0)
                return QCoreApplication::translate("Fora.Deck", "No matches in checked files. %1 files were skipped.")
                    .arg(files->analysis_progress().skipped);
        }
    }
    if (std::ranges::any_of(sources, [](const auto &source) {
            return source.state == "unavailable" || !source.unavailable_directories.isEmpty();
        }))
        return QCoreApplication::translate("Fora.Deck",
                                           "No matches in the accessible folders. Some folders could not be checked.");
    if (!expression.filters.isEmpty()) {
        if (expression.uses(search_query::file_field::duplicate))
            return QCoreApplication::translate("FileFilters",
                                               "No verified duplicates here. Check a connected folder again.");
        if (expression.uses(search_query::file_field::created))
            return QCoreApplication::translate("FileFilters",
                                               "No matching creation dates. Some files have no creation date.");
        if (target == names || target == everywhere)
            return QCoreApplication::translate(
                "FileFilters", "No matches for this combination. Remove a filter or reset the filters.");
    }
    if ((target == content || target == everywhere) && !features.ocr)
        return QCoreApplication::translate("Fora.Deck", "No matches. Text recognition in images is off.");
    return QCoreApplication::translate("Fora.Deck", "No matches in the connected folders.");
}

bool DesktopService::can_offer_ocr(const file_search_target target) const {
    using enum file_search_target;
    if ((target != everywhere && target != content && target != ocr) || !files->is_enabled() ||
        settings.value("content/ocr").toBool() || !single_folder(settings))
        return false;
    const auto &sources = files->sources();
    return sources.size() == 1 && sources.first().state != "unavailable" && content_ocr::available();
}

void DesktopService::setup_file_search(QWidget *parent, const bool request_ocr) {
    using namespace ui_helpers;
    if (profile_busy() || restart_required() || !parent)
        return;
    if (auto *existing = parent->window()->findChild<QDialog *>("file_search_setup")) {
        existing->raise();
        existing->activateWindow();
        return;
    }
    const bool quick = qobject_cast<SearchOverlay *>(parent->window()) != nullptr;
    auto *dialog = new QDialog(parent->window());
    dialog->setObjectName("file_search_setup");
    // This dialog authorizes local content access. Themes cannot alter its scope or confirmation.
    dialog->setProperty("foradeckPluginProtected", true);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Connect a folder"));
    ui_context context;
    context.settings = &settings;
    prepare_dialog(dialog, context, {600, 465}, {390, 320});
    auto *layout = new QVBoxLayout(dialog);
    auto *contents = new QWidget;
    auto *body = settings_layout(contents, QCoreApplication::translate("Fora.Deck", "Find files in one folder"));
    body->addWidget(label(
        QCoreApplication::translate(
            "Fora.Deck",
            "Search names in this folder and its subfolders. Exclusions still apply. Content stays on this computer."),
        "muted"));
    auto *path = new QLineEdit;
    path->setObjectName("setup_folder");
    field(body, QCoreApplication::translate("Fora.Deck", "Folder"), path);
    const auto permissions = file_search_setup::permissions(settings);
    const auto previous = settings.value("files/roots").toStringList();
    const auto suggestions = suggested_folders();
    path->setText(QDir::toNativeSeparators(previous.size() == 1 ? previous.first() : suggestions.value(0)));
    auto *choices = new AdaptiveToolbar;
    for (const auto &suggestion : suggestions) {
        auto *choice = button(QFileInfo(suggestion).fileName(), "quiet", "folder");
        choice->setToolTip(QDir::toNativeSeparators(suggestion));
        choices->addWidget(choice);
        connect(choice, &QPushButton::clicked, dialog, [=] { path->setText(choice->toolTip()); });
    }
    auto *browse = button(QCoreApplication::translate("Fora.Deck", "Browse…"));
    choices->addWidget(browse);
    connect(browse, &QPushButton::clicked, dialog, [=] {
        const auto folder = QFileDialog::getExistingDirectory(
            dialog, dialog->windowTitle(), path->text(), QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
        if (!folder.isEmpty())
            path->setText(QDir::toNativeSeparators(folder));
    });
    body->addLayout(choices);
    auto *ocr = new QCheckBox(QCoreApplication::translate("Fora.Deck", "Recognize text in images"));
    ocr->setObjectName("setup_ocr");
    ocr->setEnabled(content_ocr::available());
    body->addWidget(ocr);
    body->addWidget(label(recognition_status(), "caption"));
    auto *documents = new QCheckBox(QCoreApplication::translate("Fora.Deck", "Read document text"));
    documents->setObjectName("setup_documents");
    body->addWidget(documents);
    body->addWidget(label(
        QCoreApplication::translate(
            "Fora.Deck", "No model download. For example, search for LNK2019 to find a screenshot of that error."),
        "caption"));
    const auto content_roots = settings.value("content/roots").toStringList();
    const bool configured = files->is_enabled() || !previous.isEmpty() || !content_roots.isEmpty();
    const bool can_edit_sources = files->is_enabled() && single_folder(settings) &&
                                  (content_roots.isEmpty() || approved_content_folders() == previous);
    const bool reading = can_edit_sources && !content_roots.isEmpty() && settings.value("content/enabled").toBool();
    const bool read_documents = reading && settings.value("content/documents", true).toBool();
    const bool recognize = reading && settings.value("content/ocr").toBool();
    const auto editing = [can_edit_sources, path, previous] {
        return can_edit_sources && normalized_path(path->text()) == normalized_path(previous.constFirst());
    };
    auto *warning = label(QCoreApplication::translate(
        "Fora.Deck",
        "Only the folder and sources above will be searched. To keep other sources, use Settings → File search."));
    body->addWidget(warning);
    auto *replace = new QCheckBox(QCoreApplication::translate("Fora.Deck", "Replace my search scope"));
    replace->setObjectName("setup_replace");
    body->addWidget(replace);
    body->addStretch();
    layout->addWidget(scroll(contents), 1);
    auto *notice = new NotificationBanner(settings);
    layout->addWidget(notice);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Cancel)->setText(QCoreApplication::translate("Fora.Deck", "Cancel"));
    auto *apply = buttons->addButton(QCoreApplication::translate("Fora.Deck", "Connect"), QDialogButtonBox::AcceptRole);
    apply->setObjectName("setup_connect");
    apply->setProperty("primary", true);
    layout->addWidget(buttons);
    const auto refresh = [=, this] {
        const bool changed = ocr->isChecked() != recognize || documents->isChecked() != read_documents;
        const bool ready = editing() ? changed : (!configured || replace->isChecked());
        apply->setEnabled(!path->text().trimmed().isEmpty() && ready && !profile_busy() && !restart_required());
    };
    const auto update_path = [=] {
        // A different folder needs its own explicit permissions, even when selected via a suggestion.
        const bool same = editing();
        replace->setChecked(false);
        replace->setVisible(configured && !same);
        warning->setVisible(configured && !same);
        ocr->setChecked(same && recognize);
        documents->setChecked(same && read_documents);
        apply->setText(same ? QCoreApplication::translate("Fora.Deck", "Save")
                            : QCoreApplication::translate("Fora.Deck", "Connect"));
        refresh();
    };
    connect(path, &QLineEdit::textChanged, dialog, update_path);
    // Bind access when the first source is checked. A removable drive can change before Connect.
    const auto approved_volume = std::make_shared<QString>();
    const auto remember_volume = [=](bool enabled) {
        if (enabled && !(ocr->isChecked() && documents->isChecked())) {
            const QFileInfo folder(QDir::fromNativeSeparators(path->text()));
            *approved_volume = folder.isAbsolute() && folder.isDir()
                                   ? FileManager::content_volume(folder.absoluteFilePath())
                                   : QString{};
        }
    };
    for (auto *source : {ocr, documents})
        connect(source, &QCheckBox::toggled, dialog, remember_volume);
    for (auto *option : {replace, ocr, documents})
        connect(option, &QCheckBox::toggled, dialog, refresh);
    connect(this, &DesktopService::profile_state_changed, dialog, refresh);
    update_path();
    // Only the explicit OCR action can preselect this option. Saving still requires confirmation,
    // and editing the folder above clears the request.
    if (request_ocr && editing() && ocr->isEnabled() && !recognize) {
        ocr->setChecked(true);
        ocr->setFocus(Qt::ShortcutFocusReason);
    }
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dialog, [=, this] {
        if (!apply->isEnabled() || profile_busy() || restart_required())
            return;
        if (permissions != file_search_setup::permissions(settings)) {
            notice->show_message(QCoreApplication::translate(
                "Fora.Deck",
                "File search changed in another window. Close this dialog and reopen it to review access."));
            return;
        }
        const QFileInfo info(QDir::fromNativeSeparators(path->text()));
        const auto root = info.canonicalFilePath();
        const auto volume = root.isEmpty() ? QString{} : FileManager::content_volume(root);
        if (root.isEmpty() || !info.isAbsolute() || !info.isDir() || !info.isReadable() || volume.isEmpty() ||
            normalized_path(root) == normalized_path(QStorageInfo(root).rootPath())) {
            notice->show_message(
                QCoreApplication::translate("Fora.Deck", "Choose a readable folder inside a connected drive."));
            return;
        }
        if (normalized_path(info.absoluteFilePath()) != normalized_path(root)) {
            notice->show_message(
                QCoreApplication::translate("Fora.Deck", "Select the original folder instead of a link."));
            return;
        }
        if (FileManager::excludes_path(root, settings.value("files/exclusions").toStringList())) {
            notice->show_message(
                QCoreApplication::translate("Fora.Deck", "This folder is excluded in File search settings."));
            return;
        }
        const bool read = documents->isChecked() || ocr->isChecked();
        if ((read && *approved_volume != volume) ||
            (editing() && !content_roots.isEmpty() && approved_content_folders() != previous)) {
            ocr->setChecked(false);
            documents->setChecked(false);
            notice->show_message(QCoreApplication::translate(
                "Fora.Deck", "Folder unavailable or drive changed. Remove the folder and select it again."));
            return;
        }
        const QVariantMap values{
            {"files/mode", "selected"},
            {"files/roots", QStringList{root}},
            {"content/binding", profile_settings::profile_identity(settings)},
            {"content/limited", true},
            {"content/roots", read ? QStringList{root} : QStringList{}},
            {"content/volumes", read ? QVariantMap{{FileManager::saved_path_identity(root), volume}} : QVariantMap{}},
            {"content/enabled", read},
            {"content/ocr", ocr->isChecked()},
            {"content/documents", documents->isChecked()},
            {"content/photos", false},
            {"content/video", false},
            {"content/speech", false}};
        QVariantMap original;
        for (auto it = values.cbegin(); it != values.cend(); ++it) {
            original.insert(it.key(), settings.value(it.key()));
            settings.setValue(it.key(), it.value());
        }
        settings.sync();
        if (settings.status() != QSettings::NoError) {
            for (auto it = original.cbegin(); it != original.cend(); ++it) {
                if (it.value().isValid())
                    settings.setValue(it.key(), it.value());
                else
                    settings.remove(it.key());
            }
            notice->show_message(QCoreApplication::translate("Fora.Deck", "Could not save the settings file."));
            return;
        }
        const bool keep_ocr = request_ocr && editing() && ocr->isChecked() && file_target() == file_search_target::ocr;
        const bool search_was_off = !files->is_enabled();
        const QPointer<QWidget> initiator = dialog->parentWidget();
        dialog->accept();
        apply_file_settings();
        if (search_was_off && files->is_enabled())
            service_settings::offer(*this, metadata_service::entry::search, initiator);
        // Permissions are shared, but a quick search must not replace the open smart folder's source.
        if (quick && active_collection())
            return;
        // With names only, the empty state still explains how to find image text.
        set_file_target(keep_ocr ? file_search_target::ocr : file_search_target::everywhere);
        set_searching_files(true);
        if (!file_search_active())
            navigate("library");
    });
    dialog->open();
}
