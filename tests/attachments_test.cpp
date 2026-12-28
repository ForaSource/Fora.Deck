#include <atomic>
#include <QAccessible>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QFile>
#include <QFutureWatcher>
#include <QLineEdit>
#include <QMimeData>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTreeWidget>

#ifdef FORADECK_TEST_ZIP
#include <miniz.h>
#endif

#include "ArchiveStorage.h"
#include "AttachmentExport.h"
#include "attachments.h"
#include "DesktopService.h"
#include "MainWindow.h"
#include "PathHelpers.h"

namespace {
bool write_file(const QString &name, const QByteArray &contents) {
    QFile file(name);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}
}

class AttachmentsTest final : public QObject {
    Q_OBJECT
private slots:
    void explicit_clipboard_and_lifetime() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto first = directory.filePath("Отчёт 2025.txt");
        const auto second = directory.filePath("export.txt");
        QVERIFY(write_file(first, "one"));
        QVERIFY(write_file(second, "two"));
        QString temporary;
        {
            DesktopService service(nullptr, directory.path(), directory.filePath("catalog.db"));
            QTRY_VERIFY(service.is_ready());
            QVERIFY(!service.files->is_enabled());
            MainWindow window(service);
            window.show();
            auto *add = window.findChild<QAction *>("add_items");
            QVERIFY(add && add->isEnabled());
            QImage source(75, 120, QImage::Format_ARGB32);
            source.fill(QColor(192, 65, 87, 124));
            QApplication::clipboard()->setImage(source);
            add->trigger();
            auto *prepare = window.findChild<QPushButton *>("add_attachments");
            QVERIFY(prepare);
            prepare->click();
            auto *dialog = window.findChild<QDialog *>("attachments");
            QVERIFY(dialog && dialog->isVisible());
            auto *list = dialog->findChild<QTreeWidget *>("attachment_list");
            auto *paste = dialog->findChild<QPushButton *>("paste_png");
            auto *copy = dialog->findChild<QPushButton *>("copy_attachment_set");
            QVERIFY(list && paste && copy);
            QCOMPARE(list->topLevelItemCount(), 0);
            QVERIFY(!copy->isEnabled());
            auto &set = *service.attachments;
            QVERIFY(set.add(first));
            QSignalSpy errors(&set, &AttachmentSet::problem);
            QVERIFY(!set.add(first));
            QVERIFY(!set.add(directory.path()));
            QVERIFY(!set.paste_image({}));
            QCOMPARE(errors.size(), 3);
            QVERIFY(set.add(second));
            paste->click();
            QCOMPARE(set.size(), 3);
            QCOMPARE(list->topLevelItemCount(), 3);
            QVERIFY(copy->isEnabled());
            copy->click();
            const auto *mime = QApplication::clipboard()->mimeData();
            QVERIFY(mime && mime->hasUrls());
            const auto urls = mime->urls();
            QCOMPARE(urls.size(), 3);
            QCOMPARE(normalized_path(urls.first().toLocalFile()),
                     normalized_path(QFileInfo(first).canonicalFilePath()));
            QCOMPARE(normalized_path(urls[1].toLocalFile()), normalized_path(QFileInfo(second).canonicalFilePath()));
#ifdef Q_OS_LINUX
            QVERIFY(mime->data("x-special/gnome-copied-files").startsWith("copy\n"));
            QCOMPARE(mime->data("application/x-kde-cutselection"), "0");
#endif
            temporary = urls.back().toLocalFile();
            QVERIFY(temporary.endsWith(".png"));
            set.remove(1);
            QCOMPARE(set.size(), 2);
            set.clear();
            errors.clear();
            QSignalSpy changes(&set, &AttachmentSet::changed);
            QSignalSpy rebuilds(list->model(), &QAbstractItemModel::modelReset);
            const auto reads = std::make_shared<std::atomic<int>>(0);
            const auto gui_read = std::make_shared<std::atomic_bool>(false);
            const auto inspect = [reads, gui_read, gui = QThread::currentThread()](const QString &path) {
                if (QThread::currentThread() == gui)
                    *gui_read = true;
                ++*reads;
                if (path.endsWith("missing.txt"))
                    return attachment_export::selection{};
                return attachment_export::selection{path, {"id", "time", 1}, "volume"};
            };
            QStringList candidates;
            for (int i = 0; i < 257; ++i)
                candidates.append(directory.filePath(QString::number(i) + ".txt"));
            set.add_files(candidates, inspect);
            QTRY_COMPARE(changes.size(), 1);
            QCOMPARE(rebuilds.size(), 1);
            QCOMPARE(list->topLevelItemCount(), 256);
            QCOMPARE(set.paths(), candidates.mid(0, 256));
            QCOMPARE(reads->load(), 256);
            QVERIFY(!gui_read->load());
            QCOMPARE(errors.size(), 1);
            QVERIFY(!set.add_files({first}, inspect));
            QCOMPARE(reads->load(), 256);
            set.clear();
            changes.clear();
            errors.clear();
            set.add_files({first, first, directory.filePath("missing.txt"), second}, inspect);
            QTRY_COMPARE(changes.size(), 1);
            QCOMPARE(set.paths(), QStringList({first, second}));
            QCOMPARE(reads->load(), 259);
            QCOMPARE(errors.size(), 1);
            auto *pending = set.add_files({candidates.first()}, inspect);
            QVERIFY(pending);
            QSignalSpy finished(pending, &QFutureWatcherBase::finished);
            set.clear();
            QTRY_COMPARE(finished.size(), 1);
            QCOMPARE(set.size(), 0);
            dialog->accept();
            set.clear();
            QVERIFY(!set.file_data());
            QVERIFY(QFileInfo::exists(first) && QFileInfo::exists(second));
            QCOMPARE(QImage(temporary).convertToFormat(QImage::Format_ARGB32), source);
            QVERIFY(!service.files->is_enabled());
            QApplication::clipboard()->clear();
        }
        QVERIFY(!QFileInfo::exists(temporary));
    }

    void delayed_requests_recheck_the_original_set() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto first = directory.filePath("first.txt");
        const auto second = directory.filePath("Счёт #1.txt");
        QVERIFY(write_file(first, "one") && write_file(second, "two"));
        std::unique_ptr<QMimeData> retained;
        {
            DesktopService service(nullptr, directory.path(), directory.filePath("catalog.db"));
            QTRY_VERIFY(service.is_ready());
            auto &set = *service.attachments;
            QVERIFY(set.add(first) && set.add(second));
            const std::unique_ptr<QMimeData> files(set.file_data());
            QVERIFY(files && files->hasUrls());
            const auto urls = files->urls();
            QCOMPARE(urls.size(), 2);
            QCOMPARE(urls.back(), QUrl::fromLocalFile(QFileInfo(second).canonicalFilePath()));
            set.clear();
            QImage source(12, 8, QImage::Format_ARGB32);
            source.fill(Qt::red);
            QVERIFY(set.paste_image(source));
            retained.reset(set.file_data());
            set.clear();
            QCOMPARE(files->urls(), urls);
            QVERIFY(retained && retained->urls().size() == 1);
            QVERIFY(QFile::rename(second, second + ".saved"));
            QVERIFY(write_file(second, "new"));
            // No partial transfer, even if the replacement has the same size.
            QVERIFY(files->urls().isEmpty());
            QVERIFY(files->text().isEmpty());
            QVERIFY(files->data("text/uri-list").isEmpty());
#ifdef Q_OS_LINUX
            QVERIFY(files->data("x-special/gnome-copied-files").isEmpty());
#endif
            QCOMPARE(retained->urls().size(), 1);
        }
        // Clipboard or drag data can outlive the controller that offered it.
        QVERIFY(retained->urls().isEmpty());
    }

    void png_cleanup_preserves_edits_replacements_and_unrelated_files() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QStringList images;
        QString temporary, extra;
        {
            DesktopService service(nullptr, directory.path(), directory.filePath("catalog.db"));
            QTRY_VERIFY(service.is_ready());
            auto &set = *service.attachments;
            QImage source(12, 8, QImage::Format_ARGB32);
            source.fill(Qt::blue);
            for (int i = 0; i < 3; ++i)
                QVERIFY(set.paste_image(source));
            images = set.paths();
            temporary = QFileInfo(images.first()).absolutePath();
            QVERIFY(QFileInfo(temporary).fileName().startsWith("ForaDeck-attachments-"));
            const auto export_folder = QDir(temporary).filePath("personal-copy");
            QVERIFY(QDir().mkdir(export_folder));
            extra = QDir(export_folder).filePath("keep.txt");
            QVERIFY(write_file(extra, "independent copy"));
            QVERIFY(QFile::rename(images[0], images[0] + ".saved"));
            QVERIFY(write_file(images[0], "replacement"));
            QVERIFY(write_file(images[1], "edited"));
            set.clear();
            QVERIFY(QFileInfo::exists(images[2]));
        }
        QVERIFY(!QFileInfo::exists(images[2]));
        QVERIFY(QFileInfo::exists(images[0] + ".saved"));
        for (const auto &path : {images[0], images[1], extra}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.readAll(), path == images[0]   ? "replacement"
                                     : path == images[1] ? "edited"
                                                         : "independent copy");
        }
        QVERIFY(QDir().rename(temporary, directory.filePath("kept")));
    }

#ifdef Q_OS_LINUX
    void swapped_png_directory_is_never_used_for_writes_or_cleanup_data() {
        QTest::addColumn<bool>("link");
        QTest::newRow("new directory") << false;
        QTest::newRow("symlink") << true;
    }

    void swapped_png_directory_is_never_used_for_writes_or_cleanup() {
        QFETCH(bool, link);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QString temporary, other;
        {
            DesktopService service(nullptr, directory.path(), directory.filePath("catalog.db"));
            QTRY_VERIFY(service.is_ready());
            auto &set = *service.attachments;
            QImage source(12, 8, QImage::Format_ARGB32);
            source.fill(Qt::green);
            QVERIFY(set.paste_image(source));
            temporary = QFileInfo(set.paths().first()).absolutePath();
            QVERIFY(QFileInfo(temporary).fileName().startsWith("ForaDeck-attachments-"));
            QVERIFY(QDir().rename(temporary, directory.filePath("saved")));
            other = link ? directory.filePath("other") : temporary;
            QVERIFY(QDir().mkdir(other));
            if (link)
                QVERIFY(QFile::link(other, temporary));
            QVERIFY(write_file(other + "/keep.txt", "foreign"));
            set.clear();
            QVERIFY(set.paste_image(source));
            QVERIFY(QFileInfo(set.paths().first()).absolutePath() != temporary);
            QCOMPARE(QImage(set.paths().first()).convertToFormat(QImage::Format_ARGB32), source);
            QCOMPARE(QDir(other).entryList(QDir::Files), QStringList{"keep.txt"});
        }
        QCOMPARE(QDir(other).entryList(QDir::Files), QStringList{"keep.txt"});
        if (link) {
            QVERIFY(QFileInfo(temporary).isSymLink());
            QVERIFY(QFile::remove(temporary));
        } else
            QVERIFY(QDir().rename(temporary, directory.filePath("kept")));
    }
#endif

    void open_a_prefilled_set_with_accessibility() {
        QTemporaryDir directory(QDir::current().filePath("prefilled-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto first = directory.filePath("one.txt");
        const auto second = directory.filePath("two.txt");
        QVERIFY(write_file(first, "one") && write_file(second, "two"));
        DesktopService service(nullptr, directory.path(), directory.filePath("catalog.db"));
        QTRY_VERIFY(service.is_ready());
        MainWindow window(service);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto &set = *service.attachments;
        QVERIFY(set.add(first) && set.add(second));
#if QT_CONFIG(accessibility)
        const auto active = QAccessible::isActive();
        QAccessible::setActive(true);
        const auto restore = qScopeGuard([&] { QAccessible::setActive(active); });
#endif
        set.show(&window);
        auto *list = window.findChild<QTreeWidget *>("attachment_list");
        QVERIFY(list && list->isVisible());
        QCOMPARE(list->topLevelItemCount(), 2);
        QCOMPARE(list->currentItem(), list->topLevelItem(0));
#if QT_CONFIG(accessibility)
        auto *accessible = QAccessible::queryAccessibleInterface(list);
        QVERIFY(accessible && accessible->tableInterface());
        auto *cell = accessible->tableInterface()->cellAt(0, 0);
        QVERIFY(cell && !cell->rect().isEmpty());
        QCOMPARE(cell->text(QAccessible::Name), "one.txt");
#endif
    }

    void export_two_equal_names_and_recheck() {
        QTemporaryDir directory(QDir::current().filePath("export-test-XXXXXX"));
        QVERIFY(directory.isValid());
        QVERIFY(QDir().mkpath(directory.filePath("two")));
        QTemporaryDir memory;
        QVERIFY(memory.isValid());
        const auto first = memory.filePath("Счёт.txt");
        const auto second = directory.filePath("two/Счёт.txt");
        QVERIFY(write_file(first, "invoice one"));
        QVERIFY(write_file(second, "invoice two"));
        DesktopService service(nullptr, directory.path(), directory.filePath("catalog.db"));
        QTRY_VERIFY(service.is_ready());
        QWidget parent;
        parent.show();
        auto &set = *service.attachments;
        QVERIFY(set.add(first) && set.add(second));
        set.show(&parent);
        auto *share = parent.findChild<QPushButton *>("export_attachment_set");
        QVERIFY(share && share->isEnabled());
        share->click();
        auto *export_dialog = parent.findChild<QDialog *>("export_attachments");
        QVERIFY(export_dialog && export_dialog->property("foradeckPluginProtected").toBool());
        auto *name = export_dialog->findChild<QLineEdit *>("export_name");
        auto *target = export_dialog->findChild<QLineEdit *>("export_parent");
        auto *list = export_dialog->findChild<QTreeWidget *>("export_names");
        auto *confirm = export_dialog->findChild<QPushButton *>("export_confirm");
        QVERIFY(name && target && list && confirm);
        target->setText(directory.path());
        name->setText("reviewed");
        confirm->click();
        QTRY_COMPARE(list->topLevelItemCount(), 2);
        QCOMPARE(list->topLevelItem(1)->text(1), "Счёт (2).txt");
        QVERIFY(!QFileInfo::exists(directory.filePath("reviewed")));
        QVERIFY(write_file(directory.filePath("reviewed"), "arrived after preview"));
        confirm->click();
        QTRY_VERIFY(confirm->isEnabled());
        QCOMPARE(list->topLevelItemCount(), 0);
        QFile conflict(directory.filePath("reviewed"));
        QVERIFY(conflict.open(QIODevice::ReadOnly));
        QCOMPARE(conflict.readAll(), "arrived after preview");
        name->setText("ready");
        confirm->click();
        QTRY_COMPARE(list->topLevelItemCount(), 2);
        confirm->click();
        QTRY_VERIFY(confirm->isHidden());
        QVERIFY(archive::same_content(first, directory.filePath("ready/Счёт.txt")));
        QVERIFY(archive::same_content(second, directory.filePath("ready/Счёт (2).txt")));
        QCOMPARE(set.size(), 2);
    }

    void revoke_export_during_copy() {
        QTemporaryDir directory(QDir::current().filePath("export-test-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto source = directory.filePath("first.txt");
        QVERIFY(write_file(source, "original"));
        DesktopService service(nullptr, directory.path(), directory.filePath("catalog.db"));
        QTRY_VERIFY(service.is_ready());
        QWidget parent;
        parent.show();
        auto &set = *service.attachments;
        QVERIFY(set.add(source));
        set.show(&parent);
        parent.findChild<QPushButton *>("export_attachment_set")->click();
        QPointer<QDialog> dialog = parent.findChild<QDialog *>("export_attachments");
        QVERIFY(dialog);
        dialog->findChild<QLineEdit *>("export_name")->setText("reviewed");
        dialog->findChild<QLineEdit *>("export_parent")->setText(directory.path());
        auto *confirm = dialog->findChild<QPushButton *>("export_confirm");
        auto *names = dialog->findChild<QTreeWidget *>("export_names");
        QVERIFY(confirm && names);
        confirm->click();
        QTRY_COMPARE(names->topLevelItemCount(), 1);
        confirm->click();
        QVERIFY(!confirm->isEnabled());
        set.clear();
        // A cancelled or completed plan from an earlier set cannot be submitted a second time.
        QTRY_VERIFY(!dialog);
        QCOMPARE(set.size(), 0);
        QVERIFY(QFileInfo::exists(source));
    }

    void reject_changed_export_and_cancel() {
        QTemporaryDir directory(QDir::current().filePath("export-test-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto first = directory.filePath("first.txt");
        QVERIFY(write_file(first, "safe"));
        const QVector<attachment_export::selection> selection{
            {first, archive::storage::inspect_file(first), FileManager::content_volume(first)}};
        QVERIFY(!attachment_export::prepare(selection, directory.path(), "../sibling", false).error.isEmpty());
        QVERIFY(!attachment_export::prepare(selection, directory.path(), "first.txt", false).error.isEmpty());
        const auto preview = attachment_export::prepare(selection, directory.path(), "copies", false);
        QVERIFY(preview.error.isEmpty());
        QVERIFY(!attachment_export::write(preview, {[] { return true; }, {}}).complete);
        QVERIFY(!QFileInfo::exists(preview.destination()));
        QVERIFY(write_file(first, "changed"));
        QVERIFY(!attachment_export::write(preview).complete);
        QVERIFY(!QFileInfo::exists(preview.destination()));
        QVERIFY(QFileInfo::exists(first));
    }

    void recheck_whole_export_before_reporting_success_data() {
        QTest::addColumn<QString>("alteration");
        for (const auto *name : {"extra", "hidden", "replace", "source", "subfolder"})
            QTest::newRow(name) << QString::fromLatin1(name);
    }

    void recheck_whole_export_before_reporting_success() {
        QFETCH(QString, alteration);
        QTemporaryDir directory(QDir::current().filePath("export-test-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto first = directory.filePath("one.txt");
        const auto second = directory.filePath("two.txt");
        QVERIFY(write_file(first, "invoice one"));
        QVERIFY(write_file(second, "invoice two"));
        QVector<attachment_export::selection> selected;
        for (const auto &path : {first, second})
            selected.append({path, archive::storage::inspect_file(path), FileManager::content_volume(path)});
        const auto plan = attachment_export::prepare(selected, directory.path(), "copies", false);
        QVERIFY(plan.error.isEmpty());
        bool changed = false;
        const auto folder = plan.destination();
        const auto other = folder + (alteration == "hidden" ? "/.extra" : "/extra");
        const auto update = [&](const QString &path, qint64 count) {
            if (changed || count == 0 || path != second)
                return;
            if (alteration == "subfolder")
                changed = QDir().mkdir(other);
            else if (alteration == "replace")
                changed = write_file(folder + "/one.txt", "modified after the first verification");
            else if (alteration == "source")
                changed = write_file(first, "modified original");
            else
                changed = write_file(other, "unrelated");
        };
        const auto result = attachment_export::write(plan, {{}, update});
        QVERIFY(changed);
        QVERIFY(!result.complete);
        QVERIFY(!result.error.isEmpty());
        QVERIFY(QFileInfo::exists(first) && QFileInfo::exists(second));
        if (alteration != "replace" && alteration != "source")
            QVERIFY(QFileInfo::exists(other));
    }

    void zip_members_and_limits() {
#ifdef FORADECK_TEST_ZIP
        QVERIFY(attachment_export::zip_available());
        QTemporaryDir directory(QDir::current().filePath("export-test-XXXXXX"));
        QVERIFY(directory.isValid());
        QVERIFY(QDir().mkdir(directory.filePath("other")));
        const auto first = directory.filePath("Résumé.txt");
        const auto second = directory.filePath("other/Résumé.txt");
        QVERIFY(write_file(first, "one"));
        QVERIFY(write_file(second, "two"));
        QVector<attachment_export::selection> files;
        for (const auto &path : {first, second})
            files.append({path, archive::storage::inspect_file(path), FileManager::content_volume(path)});
        const auto plan = attachment_export::prepare(files, directory.path(), "copies", true);
        QVERIFY(plan.error.isEmpty());
        QCOMPARE(plan.name, "copies.zip");
        const auto outcome = attachment_export::write(plan);
        QVERIFY(outcome.complete);
        QVERIFY(!attachment_export::write(plan).complete);
        QFile file(outcome.path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto bytes = file.readAll();
        mz_zip_archive zip{};
        QVERIFY(mz_zip_reader_init_mem(&zip, bytes.constData(), static_cast<size_t>(bytes.size()), 0));
        const auto end = qScopeGuard([&] { mz_zip_reader_end(&zip); });
        QCOMPARE(mz_zip_reader_get_num_files(&zip), 2U);
        for (mz_uint i = 0; i < 2; ++i) {
            mz_zip_archive_file_stat stat{};
            QVERIFY(mz_zip_reader_file_stat(&zip, i, &stat));
            QCOMPARE(QString::fromUtf8(stat.m_filename), plan.names.at(i));
            QByteArray contents(3, Qt::Uninitialized);
            QVERIFY(mz_zip_reader_extract_to_mem(&zip, i, contents.data(), 3, 0));
            QCOMPARE(contents, i == 0 ? "one" : "two");
        }
        QFile large(directory.filePath("large.txt"));
        QVERIFY(large.open(QIODevice::WriteOnly));
        QVERIFY(large.resize(attachment_export::max_zip_bytes + 1));
        large.close();
        files.append({large.fileName(), archive::storage::inspect_file(large.fileName()),
                      FileManager::content_volume(large.fileName())});
        QVERIFY(!attachment_export::prepare(files, directory.path(), "large", true).error.isEmpty());
        QVERIFY(!QFileInfo::exists(directory.filePath("large.zip")));
#else
        QVERIFY(!attachment_export::zip_available());
#endif
    }

    void stale_set_is_not_transferred() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto first = directory.filePath("first.txt");
        const auto second = directory.filePath("second.txt");
        QVERIFY(write_file(first, "ok") && write_file(second, "ok"));
        DesktopService service(nullptr, directory.path(), directory.filePath("catalog.db"));
        QTRY_VERIFY(service.is_ready());
        auto &set = *service.attachments;
        QVERIFY(set.add(first) && set.add(second));
        QSignalSpy errors(&set, &AttachmentSet::problem);
        QVERIFY(write_file(second, "a different file"));
        QVERIFY(!set.file_data());
        QCOMPARE(errors.size(), 1);
        set.remove(1);
        std::unique_ptr<QMimeData> remaining(set.file_data());
        QVERIFY(remaining && remaining->urls().size() == 1);
        QVERIFY(QFile::rename(first, first + ".moved"));
        QVERIFY(!set.file_data());
        QCOMPARE(errors.size(), 2);
        set.clear();
        QVERIFY(QFileInfo::exists(first + ".moved"));
    }
};
QTEST_MAIN(AttachmentsTest)
#include "attachments_test.moc"
