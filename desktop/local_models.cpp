#include <functional>
#include <QButtonGroup>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QLineEdit>
#include <QProgressBar>
#include <QtConcurrentRun>
#include <utility>

#include "DesktopService.h"
#include "local_models.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;

class LocalModels final : public QDialog {
    Q_DECLARE_TR_FUNCTIONS(LocalModels)

    struct card {
        QString id;
        QFrame *body = new QFrame;
        QLabel *title = label({}, "subheading");
        QLabel *free_space = label({}, "subheading");
        QLabel *assessment = label({}, "muted");
        QPushButton *download = button({}, "primary", "download");
        QPushButton *activate = button({}, "primary");
        QPushButton *remove = button(tr("Remove"), "quiet", "trash");
    };

    DesktopService &service;
    ContentModels &models;
    QLocale locale;
    model_task task;
    model_catalog::machine hardware;
    QFutureWatcher<model_catalog::machine> inspection;
    QVector<card> cards;
    QLabel *description = label({});
    QLabel *capacity = label({}, "caption");
    QLabel *specifications = label({}, "caption");
    QPushButton *refresh_pc = button(tr("Refresh"), "quiet", "refresh");
    QPushButton *details = button(tr("PC details"), "quiet", "info");
    QLabel *availability = label({}, "muted");
    QWidget *external = new QWidget;
    QLineEdit *file = new QLineEdit;
    QPushButton *choose = button(tr("Choose file…"), nullptr, "folder");
    QPushButton *detach = button(tr("Detach"), "quiet");
    QLabel *operation = label({});
    QLabel *amount = label({}, "caption");
    QProgressBar *bar = new QProgressBar;
    QPushButton *cancel = button(tr("Cancel download"));
    QString retry_id;
    bool busy = false;
    bool checking = true;

    static QString task_name(model_task kind) {
        switch (kind) {
        case model_task::visuals:
            return tr("Pictures and frames");
        case model_task::speech:
            return tr("Speech in audio and video");
        case model_task::text:
            return tr("Text meaning");
        case model_task::speakers:
            return tr("Speakers");
        }
        return {};
    }

    QString purpose() const {
        switch (task) {
        case model_task::visuals:
            return tr("Names are searchable without a model. A model lets you find pictures and video scenes by "
                      "description and look for similar images.");
        case model_task::speech:
            return tr("Search by file name without a model. Whisper turns speech into searchable text and links "
                      "matches to the recording.");
        case model_task::text:
            return tr("Find words in documents without a model. Matching passages with different wording would "
                      "require a semantic search model.");
        case model_task::speakers:
            return tr("Search transcripts without speaker labels. A speaker model would separate the voices in a "
                      "conversation.");
        }
        return {};
    }

    bool writable() const { return !models.busy() && !service.profile_busy() && !service.restart_required(); }

    QString bytes(qint64 value) const {
        if (value < 0)
            return tr("Unknown");
        return value < 1024 ? tr("%1 B").arg(locale.toString(value)) : locale.formattedDataSize(value, 2);
    }

    void inspect() {
        checking = true;
        refresh_pc->setEnabled(false);
        details->setEnabled(false);
        specifications->hide();
        capacity->setText(tr("Checking this PC locally…"));
        inspection.setFuture(
            QtConcurrent::run([profile = models.profile_directory()] { return model_catalog::inspect(profile); }));
        refresh();
    }

    void show_hardware() {
        hardware = inspection.result();
        checking = false;
        refresh_pc->setEnabled(true);
        details->setEnabled(true);
        capacity->setText(tr("Free RAM %1 of %2 · Free disk space %3")
                              .arg(bytes(hardware.free_ram), bytes(hardware.total_ram), bytes(hardware.free_disk)));
        const auto count = [](int number) { return number > 0 ? QString::number(number) : tr("Unknown"); };
        auto cpu = QStringList{hardware.processor, hardware.architecture, hardware.instructions.join(", ")};
        cpu.removeAll(QString{});
        specifications->setText(
            tr("%1 · Cores %2 · Threads %3\nGraphics %4 · Free video memory %5\nThese models run on the CPU.")
                .arg(cpu.join(" · "), count(hardware.cores), count(hardware.threads),
                     hardware.adapter.isEmpty() ? tr("Unknown") : hardware.adapter, bytes(hardware.free_vram)));
        specifications->setVisible(details->isChecked());
        refresh();
    }

    void ask(const QString &title, const QString &text, const QString &accept, std::function<void()> action) {
        auto *prompt =
            new QMessageBox(QMessageBox::Question, title, text, QMessageBox::Yes | QMessageBox::Cancel, this);
        prompt->setProperty("foradeckPluginProtected", true);
        prompt->setAttribute(Qt::WA_DeleteOnClose);
        prompt->setTextFormat(Qt::PlainText);
        prompt->button(QMessageBox::Yes)->setIcon({});
        prompt->button(QMessageBox::Cancel)->setIcon({});
        prompt->button(QMessageBox::Yes)->setText(accept);
        prompt->button(QMessageBox::Cancel)->setText(tr("Cancel"));
        prompt->setDefaultButton(QMessageBox::Cancel);
        prompt->setEscapeButton(QMessageBox::Cancel);
        connect(prompt, &QDialog::finished, this, [this, action = std::move(action)](int answer) {
            if (answer == QMessageBox::Yes && writable())
                action();
        });
        prompt->open();
    }

    void choose_file() {
        auto *picker = new QFileDialog(this, tr("Choose a multilingual Whisper model"), {}, "Whisper (*.bin)");
        picker->setProperty("foradeckPluginProtected", true);
        picker->setAttribute(Qt::WA_DeleteOnClose);
        picker->setFileMode(QFileDialog::ExistingFile);
        picker->setSupportedSchemes({"file"});
        connect(picker, &QFileDialog::fileSelected, this, [this](const QString &path) {
            if (!writable() || path.isEmpty())
                return;
            ask(tr("Use an external model?"),
                tr("Allow Fora.Deck to read this file and use it for speech recognition?\n\n%1\n\n"
                   "The file format will be checked. The file is outside the verified catalog. "
                   "Only continue if you trust its source.")
                    .arg(QDir::toNativeSeparators(path)),
                tr("Use"), [this, path] { models.attach_speech(path); });
        });
        picker->open();
    }

    void download(const model_catalog::pack &pack) {
        ask(tr("Download and use this model?"),
            tr("Download %1 (%2) from %3? After verification it will become the active model for “%4”.")
                .arg(pack.name, bytes(pack.bytes()), QUrl(pack.source).host(), task_name(pack.task)),
            tr("Download and use"), [this, id = pack.id] {
                retry_id = id;
                models.download(id);
                refresh();
            });
    }

    void remove(const model_catalog::pack &pack) {
        const auto stored = models.stored_bytes(pack.id);
        const auto selected = models.selected(pack.task);
        auto impact = tr("The current selection will stay the same.");
        if (selected == pack.id)
            impact = pack.task == model_task::speech
                         ? tr("Transcription will stop until you choose another speech model.")
                         : tr("Visual search will stop until you choose another image model.");
        ask(tr("Remove model?"),
            tr("%1 · %2\nFree up %3 in this profile?\n\n%4")
                .arg(pack.name, task_name(pack.task), bytes(stored), impact),
            tr("Remove"), [this, id = pack.id, kind = pack.task, selected, stored] {
                if (models.selected(kind) == selected && models.stored_bytes(id) == stored)
                    models.remove_pack(id);
            });
    }

    void add_card(QVBoxLayout *layout, const model_catalog::pack &pack) {
        card row{pack.id};
        row.body->setProperty("card", true);
        auto *content = new QVBoxLayout(row.body);
        const int gap = appearance::scaled(service.settings, 14);
        content->setContentsMargins(gap, gap, gap, gap);
        content->setSpacing(appearance::scaled(service.settings, 8));
        auto *header = new QHBoxLayout;
        header->setSpacing(10);
        header->addWidget(icon_badge(pack.task == model_task::visuals ? "image" : "activity",
                                     appearance::scaled(service.settings, 36)));
        auto *heading = new QVBoxLayout;
        heading->setSpacing(3);
        heading->addWidget(row.title);
        header->addLayout(heading, 1);
        content->addLayout(header);
        const auto requirements = pack.task == model_task::visuals ? QStringLiteral("ONNX Runtime · x86-64 SSE2")
                                                                   : QStringLiteral("whisper-cli · FFmpeg");
        auto *metadata =
            label(tr("%1 · %2 · %3 · Revision %4\n%5")
                      .arg(pack.languages, pack.precision, pack.license, pack.revision.left(10), requirements),
                  "caption");
        metadata->setToolTip(pack.revision);
        heading->addWidget(metadata);
        if (!pack.note.isEmpty())
            content->addWidget(label(pack.note));
        auto *sizes = new AdaptiveToolbar;
        sizes->setSpacing(appearance::scaled(service.settings, 12));
        const auto add_figure = [sizes](const QString &name, QLabel *value) {
            auto *cell = new QWidget;
            auto *layout = new QVBoxLayout(cell);
            layout->setContentsMargins(0, 0, 0, 0);
            layout->setSpacing(2);
            auto *caption = label(name, "caption");
            caption->setWordWrap(false);
            layout->addWidget(caption);
            value->setWordWrap(false);
            value->setAccessibleName(name);
            layout->addWidget(value);
            sizes->addWidget(cell, 1);
        };
        add_figure(tr("Download"), label(bytes(pack.bytes()), "subheading"));
        add_figure(tr("Installed size"), label(bytes(pack.bytes()), "subheading"));
        add_figure(tr("RAM budget"), label(bytes(pack.memory_bytes), "subheading"));
        add_figure(tr("Free space needed"), row.free_space);
        content->addLayout(sizes);
        const auto speed = pack.task == model_task::speech    ? tr("Time per hour of audio")
                           : pack.task == model_task::visuals ? tr("Images per second")
                                                              : tr("Texts per second");
        const auto &sample = pack.observed;
        const auto missing = tr("Not measured");
        const auto rate =
            sample.throughput > 0
                ? (pack.task == model_task::speech ? tr("%1 min").arg(locale.toString(60.0 / sample.throughput, 'f', 1))
                                                   : locale.toString(sample.throughput, 'f', 1))
                : missing;
        const auto quality =
            sample.quality >= 0 ? sample.metric + " " + locale.toString(sample.quality * 100, 'f', 1) + '%' : missing;
        const auto measurements =
            tr("Peak RAM — %1 · Peak VRAM — %2\n%3 — %4 · Quality — %5")
                .arg(sample.peak_ram >= 0 ? bytes(sample.peak_ram) : missing,
                     sample.peak_vram >= 0 ? bytes(sample.peak_vram) : missing, speed, rate, quality);
        auto *stats = label(measurements, "caption");
        if (!sample.workload.isEmpty())
            stats->setText(measurements + '\n' +
                           tr("%1 · %2 · %3 threads").arg(sample.workload, sample.processor).arg(sample.threads));
        stats->setVisible(false);
        auto *show_stats = button(tr("Measurements"), "quiet", "activity");
        show_stats->setCheckable(true);
        show_stats->setAccessibleDescription(stats->text());
        connect(show_stats, &QPushButton::toggled, stats, &QWidget::setVisible);
        content->addWidget(row.assessment);
        row.download->setObjectName("local_model_download_" + pack.id);
        row.activate->setObjectName("local_model_use_" + pack.id);
        row.remove->setObjectName("local_model_remove_" + pack.id);
        settings_actions(content, {row.download, row.activate, show_stats, row.remove});
        content->addWidget(stats);
        connect(row.download, &QPushButton::clicked, this, [this, id = pack.id] {
            if (const auto *entry = models.find(id); entry && writable())
                download(*entry);
        });
        connect(row.activate, &QPushButton::clicked, this, [this, id = pack.id] {
            if (writable())
                models.use(id);
        });
        connect(row.remove, &QPushButton::clicked, this, [this, id = pack.id] {
            if (const auto *entry = models.find(id); entry && writable())
                remove(*entry);
        });
        cards.append(row);
        layout->addWidget(row.body);
    }

    void update_card(const card &row, bool supported, const model_catalog::assessment &fit, bool installed) {
        const auto *pack = models.find(row.id);
        if (!pack || pack->task != task || checking) {
            row.body->hide();
            return;
        }
        const auto stored = models.stored_bytes(row.id);
        const auto selected = models.selected(task);
        const bool current = selected == row.id && installed;
        row.body->setVisible(supported || installed || stored > 0);
        auto title = pack->name;
        if (current)
            title += " · " + tr("In use");
        else if (installed)
            title += " · " + tr("Installed");
        else if (stored > 0)
            title += " · " + tr("Incomplete");
        row.title->setText(title);
        row.free_space->setText(bytes(fit.disk_required));
        row.free_space->parentWidget()->setVisible(!installed && fit.disk_required > 0);
        row.assessment->setText(fit.recommended ? tr("Recommended for your PC") + " · " + fit.explanation
                                                : fit.explanation);
        row.assessment->setVisible(!row.assessment->text().isEmpty());
        const auto switching =
            !selected.isEmpty() || (task == model_task::speech && !models.external_speech().isEmpty());
        row.download->setText(row.id == retry_id ? tr("Retry") : tr("Download and use"));
        row.download->setVisible(!installed && supported && fit.compatible && models.transfer_id() != row.id);
        row.activate->setText(switching ? tr("Switch") : tr("Use"));
        row.activate->setVisible(installed && !current && supported && fit.compatible);
        row.remove->setVisible(stored > 0);
        for (auto *action : {row.download, row.activate, row.remove}) {
            action->setEnabled(writable());
            action->setAccessibleName(action->text() + " · " + pack->name);
        }
    }

    void update_progress() {
        const bool downloading = models.downloading();
        const auto id = models.transfer_id();
        if (downloading && !id.isEmpty())
            retry_id = id;
        auto status = models.busy() ? models.status() : models.error();
        if (const auto *pack = models.find(id))
            status = pack->name + " · " + status;
        operation->setText(status);
        operation->setVisible(!status.isEmpty());
        const auto total = models.transfer_size();
        bar->setVisible(downloading);
        amount->setVisible(downloading && total > 0);
        cancel->setVisible(downloading);
        if (downloading) {
            bar->setRange(0, total > 0 ? 1000 : 0);
            if (total > 0) {
                const auto received = qBound<qint64>(0, models.received(), total);
                bar->setValue(static_cast<int>(1000.0 * received / total));
                const auto network = models.transferred();
                const auto local = received - network;
                amount->setText(
                    local > 0 ? tr("Downloaded %1 · Reused %2 · %3 left")
                                    .arg(bytes(network), bytes(local), bytes(total - received))
                              : tr("%1 of %2 · %3 left").arg(bytes(received), bytes(total), bytes(total - received)));
                amount->setToolTip(tr("%1 bytes received · %2 bytes left")
                                       .arg(locale.toString(network), locale.toString(total - received)));
            }
        }
    }

    void refresh() {
        busy = models.busy();
        update_progress();
        if (!busy && !retry_id.isEmpty() && models.installed(retry_id))
            retry_id.clear();
        const bool speech = task == model_task::speech;
        const bool supported =
            task == model_task::visuals ? hardware.onnx : speech && hardware.whisper && hardware.video;
        QString reason;
        if (task == model_task::text || task == model_task::speakers)
            reason = tr("This build has no engine or model packages for this task.");
        else if (!checking && !supported)
            reason = speech ? tr("Speech recognition needs whisper-cli and FFmpeg. Add them to PATH and restart.")
                            : tr("This build has no compatible ONNX Runtime for image search.");
        else if (!checking && task == model_task::visuals && !hardware.video)
            reason = tr("Pictures are supported. Add FFmpeg to PATH and restart to search video frames.");
        availability->setText(reason);
        availability->setVisible(!reason.isEmpty());
        external->setVisible(speech);
        const auto path = QDir::toNativeSeparators(models.external_speech());
        file->setVisible(!path.isEmpty());
        file->setText(path);
        file->setCursorPosition(path.size());
        choose->setEnabled(writable() && !checking);
        detach->setVisible(!path.isEmpty());
        detach->setEnabled(writable());
        QSet<QString> installed;
        for (const auto &pack : models.catalog())
            if (pack.task == task && models.installed(pack.id))
                installed.insert(pack.id);
        const auto assessment = model_catalog::compare(models.catalog(), task, hardware, installed);
        for (const auto &row : std::as_const(cards))
            update_card(row, supported, assessment.value(row.id), installed.contains(row.id));
    }

public:
    LocalModels(DesktopService &owner, QWidget *parent, model_task initial)
        : QDialog(parent), service(owner), models(*owner.files->models()),
          locale(Localization::language(owner.settings.value("interface/language", "system").toString())),
          task(initial) {
        setObjectName("local_models");
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(tr("Local models"));
        ui_context context;
        context.settings = &service.settings;
        prepare_dialog(this, context, {780, 650}, {375, 345});
        auto *outer = new QVBoxLayout(this);
        outer->setContentsMargins(0, 0, 0, 0);
        auto *body = new QWidget;
        auto *layout = settings_layout(body, windowTitle());
        outer->addWidget(ui_helpers::scroll(body), 1);
        layout->addWidget(
            label(tr("Choices apply immediately. They do not enable analysis or change folder access."), "caption"));
        auto *tasks = new QButtonGroup(this);
        tasks->setObjectName("local_model_task");
        auto *choices = new AdaptiveToolbar;
        for (auto kind : {model_task::visuals, model_task::speech, model_task::text, model_task::speakers}) {
            auto *option = button(task_name(kind), "quiet");
            option->setCheckable(true);
            tasks->addButton(option, static_cast<int>(kind));
            option->setChecked(kind == task);
            choices->addWidget(option);
            connect(option, &QPushButton::clicked, this, [this, kind] {
                task = kind;
                description->setText(purpose());
                refresh();
            });
        }
        layout->addLayout(choices);
        description->setText(purpose());
        layout->addWidget(description);
        auto *computer = new AdaptiveToolbar;
        computer->addWidget(capacity, 1);
        details->setCheckable(true);
        computer->addWidget(details);
        computer->addWidget(refresh_pc);
        layout->addLayout(computer);
        layout->addWidget(specifications);
        layout->addWidget(availability);
        connect(details, &QPushButton::toggled, specifications, &QWidget::setVisible);
        connect(refresh_pc, &QPushButton::clicked, this, &LocalModels::inspect);
        connect(&inspection, &QFutureWatcherBase::finished, this, &LocalModels::show_hardware);

        auto *speech = new QVBoxLayout(external);
        speech->setContentsMargins(0, 0, 0, 0);
        speech->setSpacing(6);
        speech->addWidget(label(tr("External Whisper file · Outside the verified catalog"), "caption"));
        file->setReadOnly(true);
        file->setObjectName("local_model_external_file");
        file->setAccessibleName(tr("Active external model"));
        speech->addWidget(file);
        choose->setObjectName("local_model_choose");
        detach->setObjectName("local_model_detach");
        settings_actions(speech, {choose, detach});
        connect(choose, &QPushButton::clicked, this, &LocalModels::choose_file);
        connect(detach, &QPushButton::clicked, this, [this] {
            const auto path = models.external_speech();
            ask(tr("Detach this model?"),
                tr("Transcription will stop. This file will stay on disk.\n\n%1").arg(QDir::toNativeSeparators(path)),
                tr("Detach"), [this, path] {
                    if (models.external_speech() == path)
                        models.detach_speech();
                });
        });
        layout->addWidget(external);
        for (const auto &pack : models.catalog())
            add_card(layout, pack);
        layout->addStretch(1);

        auto *footer = new QVBoxLayout;
        footer->setContentsMargins(20, 0, 20, 12);
        footer->addWidget(operation);
        footer->addWidget(amount);
        bar->setObjectName("local_model_progress");
        bar->setAccessibleName(tr("Model download"));
        bar->setTextVisible(false);
        bar->setFixedHeight(appearance::scaled(service.settings, 8));
        footer->addWidget(bar);
        auto *actions = new QHBoxLayout;
        cancel->setObjectName("local_model_cancel");
        actions->addWidget(cancel);
        actions->addStretch();
        auto *done = button(tr("Close"));
        actions->addWidget(done);
        footer->addLayout(actions);
        outer->addLayout(footer);
        connect(done, &QPushButton::clicked, this, &QDialog::accept);
        connect(cancel, &QPushButton::clicked, &models, &ContentModels::cancel);
        connect(&models, &ContentModels::changed, this, &LocalModels::refresh);
        connect(&models, &ContentModels::progress, this, [this] {
            if (busy && models.busy())
                update_progress();
            else
                refresh();
        });
        connect(&service, &DesktopService::profile_state_changed, this, [this] {
            if (service.restart_required())
                close();
            else
                refresh();
        });
        connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, &QDialog::reject);
        for (auto *action : findChildren<QPushButton *>())
            action->setAutoDefault(false);
        inspect();
    }
};
}

void local_models::open(DesktopService &service, QWidget *parent, model_task initial) {
    if (!parent || !service.files || service.restart_required())
        return;
    if (auto *existing = parent->window()->findChild<QDialog *>("local_models")) {
        if (auto *tasks = existing->findChild<QButtonGroup *>("local_model_task"))
            if (auto *choice = tasks->button(static_cast<int>(initial)))
                choice->click();
        existing->raise();
        existing->activateWindow();
        return;
    }
    auto *dialog = new LocalModels(service, parent->window(), initial);
    dialog->open();
}
