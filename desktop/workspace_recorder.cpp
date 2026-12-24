#include <algorithm>
#include <QCheckBox>
#include <QComboBox>
#include <QFutureWatcher>
#include <QLineEdit>
#include <QSpinBox>
#include <QtConcurrentRun>
#include <QTreeWidget>

#include "DesktopService.h"
#include "UiHelpers.h"
#include "workspace_automation.h"

namespace {
using ui_helpers::button;
using ui_helpers::field;
using ui_helpers::label;
using ui_helpers::settings_actions;

enum class pick_target { button, disconnected, ready };

bool can_record(const workspace_item &item) {
    return item.enabled && item.kind == workspace_item_kind::application && item.application_id && !item.browser_set;
}

bool same_indicator(workspace_control left, workspace_control right) {
    left.label.clear();
    right.label.clear();
    return left == right;
}
}

bool record_workspace_actions(DesktopService &service, const ui_context &context, QWidget *parent,
                              workspace_record &workspace, const workspace_resource_editor &edit) {
    auto draft = workspace;
    if (std::ranges::none_of(draft.items, can_record)) {
        if (draft.items.size() >= foradeck::workspace_item_limit)
            return false;
        auto item = edit(parent, workspace_item_kind::application, false);
        if (!item || !can_record(*item))
            return false;
        draft.items.append(std::move(*item));
    }

    QDialog dialog(parent);
    dialog.setObjectName("workspace_recorder");
    dialog.setWindowTitle(QCoreApplication::translate("Automation", "Record actions"));
    ui_helpers::prepare_dialog(&dialog, context, {710, 750}, {370, 420});
    auto *outer = new QVBoxLayout(&dialog);
    auto *state = label({}, "subheading");
    state->setObjectName("automation_state");
    outer->addWidget(state);
    auto *body = new QWidget;
    auto *layout = new QVBoxLayout(body);
    layout->setContentsMargins(8, 8, 8, 8);
    outer->addWidget(ui_helpers::scroll(body), 1);
    layout->addWidget(label(
        QCoreApplication::translate(
            "Automation", "Only the selected client and resources you add participate. Pick public button and status "
                          "labels. Do not select private text or codes. No keystrokes or screenshots are recorded."),
        "muted"));
    auto *client = new QComboBox;
    client->setObjectName("automation_client");
    field(layout, QCoreApplication::translate("Automation", "Client to open or reuse"), client);
    int existing = -1;
    for (int i = 0; i < draft.items.size(); ++i) {
        const auto &item = draft.items[i];
        if (item.condition)
            existing = i;
        if (can_record(item))
            client->addItem(workspace_item_label(item, service.catalog().applications), i);
    }
    if (existing >= 0 && client->findData(existing) >= 0)
        client->setCurrentIndex(client->findData(existing));
    auto *manual = new QCheckBox(QCoreApplication::translate("Automation", "I will confirm readiness on each run"));
    manual->setObjectName("automation_manual");
    layout->addWidget(manual);
#ifdef Q_OS_WIN
    const bool interactive = QGuiApplication::platformName() == "windows";
#else
    const bool interactive = false;
#endif
    if (!interactive)
        layout->addWidget(label(
            QCoreApplication::translate(
                "Automation",
                "This session supports manual checks. Windows UI Automation requires an interactive Windows desktop."),
            "muted"));
    auto *open = button(QCoreApplication::translate("Automation", "Open client now"), nullptr, "play");
    layout->addWidget(open, 0, Qt::AlignLeft);
    auto *automatic = new QWidget;
    auto *automatic_layout = new QVBoxLayout(automatic);
    automatic_layout->setContentsMargins(0, 0, 0, 0);
    automatic_layout->addWidget(label(
        QCoreApplication::translate(
            "Automation", "Choose a picker, then point to the control in the client for four seconds. Pick the button "
                          "and disconnected status first. Connect in the client, then pick the same status again."),
        "muted"));
    auto *action = button(QCoreApplication::translate("Automation", "Pick button"));
    auto *idle = button(QCoreApplication::translate("Automation", "Pick disconnected text"));
    auto *ready = button(QCoreApplication::translate("Automation", "Pick ready text"));
    settings_actions(automatic_layout, {action, idle, ready});
    auto *selectors = label({});
    automatic_layout->addWidget(selectors);
    auto *ready_text = new QLineEdit;
    ready_text->setObjectName("automation_ready");
    ready_text->setMaxLength(128);
    field(automatic_layout, QCoreApplication::translate("Automation", "Exact ready text"), ready_text);
    auto *placement = new QCheckBox(QCoreApplication::translate("Automation", "Save the selected window position"));
    automatic_layout->addWidget(placement);
    layout->addWidget(automatic);
    auto *timeout = new QSpinBox;
    timeout->setRange(1, 600);
    timeout->setObjectName("automation_timeout");
    field(layout, QCoreApplication::translate("Automation", "Readiness timeout in seconds"), timeout);
    layout->addWidget(label(
        QCoreApplication::translate("Automation", "Check resources that must wait. Select the entire browser profile "
                                                  "if it restores tabs. This only controls what Fora.Deck opens."),
        "muted"));
    auto *dependencies = new QTreeWidget;
    dependencies->setObjectName("automation_dependencies");
    dependencies->setAccessibleName(QCoreApplication::translate("Automation", "Resources that wait for readiness"));
    dependencies->setRootIsDecorated(false);
    dependencies->setHeaderHidden(true);
    dependencies->setMinimumHeight(appearance::scaled(service.settings, 90));
    layout->addWidget(dependencies);
    auto *add = new QComboBox;
    add->addItems(
        {QCoreApplication::translate("Workspaces", "Application"), QCoreApplication::translate("Workspaces", "File"),
         QCoreApplication::translate("Workspaces", "Folder"), QCoreApplication::translate("Workspaces", "Link"),
         QCoreApplication::translate("Workspaces", "Browser set")});
    add->setAccessibleName(QCoreApplication::translate("Automation", "Resource type"));
    auto *include = button(QCoreApplication::translate("Automation", "Add for replay"), nullptr, "add");
    auto *add_row = new ui_helpers::AdaptiveToolbar;
    add_row->addWidget(add);
    add_row->addWidget(include);
    layout->addLayout(add_row);
    auto *clear = button(QCoreApplication::translate("Automation", "Remove check and dependencies"), "quiet", "trash");
    clear->setVisible(existing >= 0);
    layout->addWidget(clear, 0, Qt::AlignLeft);
    auto *note = label({}, "muted");
    outer->addWidget(note);
    auto *start = button(QCoreApplication::translate("Automation", "Start recording"), "primary", "play");
    start->setObjectName("automation_start");
    auto *pause = button(QCoreApplication::translate("Automation", "Pause"));
    pause->setObjectName("automation_pause");
    auto *stop = button(QCoreApplication::translate("Automation", "Finish recording"), "primary", "stop");
    stop->setObjectName("automation_stop");
    auto *cancel = button(QCoreApplication::translate("Fora.Deck", "Cancel"));
    cancel->setObjectName("automation_cancel");
    settings_actions(outer, {start, pause, stop, cancel});

    workspace_condition rule;
    std::optional<workspace_window> selected_window;
    bool recording = false;
    bool paused = false;
    bool picking = false;
    quint64 generation = 0;
    const auto source = [&] { return client->currentData().toInt(); };
    const auto fill_dependencies = [&] {
        dependencies->clear();
        for (int i = source() + 1; i < draft.items.size(); ++i) {
            const auto &item = draft.items[i];
            auto *row = new QTreeWidgetItem(dependencies, {workspace_item_label(item, service.catalog().applications)});
            row->setData(0, Qt::UserRole, i);
            row->setCheckState(0, item.requires_ready || existing < 0 ? Qt::Checked : Qt::Unchecked);
        }
    };
    const auto sync = [&] {
        const auto active = recording && !paused && !picking;
        state->setText(!recording ? QCoreApplication::translate("Automation", "Review the recording scope")
                       : paused
                           ? QCoreApplication::translate("Automation", "Recording paused")
                           : QCoreApplication::translate("Automation", "Recording · %1").arg(client->currentText()));
        start->setVisible(!recording);
        client->setEnabled(!recording);
        manual->setEnabled(interactive && !recording);
        automatic->setVisible(!manual->isChecked());
        automatic->setEnabled(active);
        open->setEnabled(active);
        timeout->setEnabled(!recording || active);
        dependencies->setEnabled(active);
        include->setEnabled(active && draft.items.size() < foradeck::workspace_item_limit);
        add->setEnabled(include->isEnabled());
        clear->setEnabled(!recording);
        pause->setVisible(recording);
        pause->setText(paused ? QCoreApplication::translate("Automation", "Resume")
                              : QCoreApplication::translate("Automation", "Pause"));
        stop->setVisible(recording);
        stop->setEnabled(!picking);
        placement->setEnabled(selected_window && service.workspace_runs().desktop().can_place);
        selectors->setText(QCoreApplication::translate("Automation", "Button “%1” · Disconnected “%2”")
                               .arg(rule.button.label.isEmpty() ? QStringLiteral("—") : rule.button.label,
                                    rule.status.label.isEmpty() ? QStringLiteral("—") : rule.status.label));
    };
    const auto select_client = [&] {
        rule = draft.items[source()].condition.value_or(workspace_condition{});
        manual->setChecked(!interactive || (draft.items[source()].condition && rule.manual));
        timeout->setValue(rule.timeout_seconds);
        ready_text->setText(rule.ready_text);
        selected_window.reset();
        placement->setChecked(false);
        fill_dependencies();
        sync();
    };
    QObject::connect(client, &QComboBox::currentIndexChanged, &dialog, select_client);
    QObject::connect(manual, &QCheckBox::toggled, &dialog, sync);
    QObject::connect(start, &QPushButton::clicked, &dialog, [&] {
        recording = true;
        note->clear();
        sync();
    });
    QObject::connect(pause, &QPushButton::clicked, &dialog, [&] {
        paused = !paused;
        ++generation;
        picking = false;
        note->clear();
        sync();
    });
    QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(open, &QPushButton::clicked, &dialog, [&] {
        const auto &item = draft.items[source()];
        const auto request = item.launch_profile.isEmpty()
                                 ? service.request_launch(item.application_id)
                                 : service.request_launch_profile(item.application_id, item.launch_profile);
        note->setText(request ? QCoreApplication::translate("Automation", "Launch requested. Check the client window.")
                              : QCoreApplication::translate("Automation", "Could not request the client launch."));
    });
    const auto pick = [&](const pick_target target) {
        const auto *app = service.model.find(draft.items[source()].application_id);
        if (!app || !recording || paused || picking)
            return;
        const auto token = ++generation;
        picking = true;
        sync();
        note->setText(
            QCoreApplication::translate("Automation", "Point to the selected control now. Picking in 4 seconds…"));
        QTimer::singleShot(4000, Qt::PreciseTimer, &dialog, [&, token, target, app = *app] {
            if (token != generation)
                return;
            using pick_result = std::pair<std::optional<workspace_selection>, QString>;
            auto *watcher = new QFutureWatcher<pick_result>(&dialog);
            QObject::connect(watcher, &QFutureWatcherBase::finished, &dialog, [&, watcher, token, target] {
                watcher->deleteLater();
                if (token != generation)
                    return;
                picking = false;
                const auto [picked, issue] = watcher->result();
                if (!picked || (selected_window && !same_workspace_window(*selected_window, picked->window))) {
                    note->setText(issue.isEmpty()
                                      ? QCoreApplication::translate(
                                            "Automation", "No unique accessible control in this client window. Check "
                                                          "the selection or use manual confirmation.")
                                      : issue);
                } else if (target == pick_target::ready && !same_indicator(picked->control, rule.status)) {
                    note->setText(
                        QCoreApplication::translate("Automation", "Pick the same status control in its ready state."));
                } else {
                    selected_window = picked->window;
                    rule.application_key = workspace_application_key(picked->window.executable);
                    rule.window_class = picked->window_class;
                    rule.window_id = picked->window_id;
                    if (target == pick_target::button)
                        rule.button = picked->control;
                    else if (target == pick_target::disconnected)
                        rule.status = picked->control;
                    else
                        ready_text->setText(picked->control.label);
                    note->setText(
                        QCoreApplication::translate("Automation", "Recorded. Review the labels before saving."));
                }
                sync();
            });
            watcher->setFuture(QtConcurrent::run([app, target] {
                pick_result result;
                result.first = pick_workspace_control(workspace_executable(app), target == pick_target::button,
                                                      std::nullopt, &result.second);
                return result;
            }));
        });
    };
    QObject::connect(action, &QPushButton::clicked, &dialog, [&] { pick(pick_target::button); });
    QObject::connect(idle, &QPushButton::clicked, &dialog, [&] { pick(pick_target::disconnected); });
    QObject::connect(ready, &QPushButton::clicked, &dialog, [&] { pick(pick_target::ready); });
    QObject::connect(include, &QPushButton::clicked, &dialog, [&] {
        const auto browser = add->currentIndex() == 4;
        const auto kind =
            browser ? workspace_item_kind::application : static_cast<workspace_item_kind>(add->currentIndex());
        if (auto item = edit(&dialog, kind, browser)) {
            auto *row =
                new QTreeWidgetItem(dependencies, {workspace_item_label(*item, service.catalog().applications)});
            row->setData(0, Qt::UserRole, static_cast<int>(draft.items.size()));
            row->setCheckState(0, Qt::Checked);
            draft.items.append(std::move(*item));
            sync();
        }
    });
    QObject::connect(clear, &QPushButton::clicked, &dialog, [&] {
        if (!ui_helpers::confirm(
                &dialog, QCoreApplication::translate("Automation", "Remove readiness check"),
                QCoreApplication::translate("Automation", "All resources will open without waiting for readiness.")))
            return;
        for (auto &item : workspace.items) {
            item.condition.reset();
            item.requires_ready = false;
        }
        dialog.accept();
    });
    QObject::connect(stop, &QPushButton::clicked, &dialog, [&] {
        auto result = manual->isChecked() ? workspace_condition{} : rule;
        result.manual = manual->isChecked();
        result.timeout_seconds = timeout->value();
        if (!result.manual)
            result.ready_text = ready_text->text();
        if (!foradeck::valid_workspace_condition(result)) {
            note->setText(QCoreApplication::translate(
                "Automation", "Pick the button and disconnected status. Provide a different ready status."));
            return;
        }
        for (int i = 0; i < draft.items.size(); ++i) {
            if (draft.items[i].requires_ready && i <= source()) {
                note->setText(
                    QCoreApplication::translate("Automation", "Move the client before every dependent resource."));
                return;
            }
        }
        for (auto &item : draft.items) {
            item.condition.reset();
            item.requires_ready = false;
        }
        auto &item = draft.items[source()];
        item.reuse_existing = true;
        item.condition = std::move(result);
        if (placement->isChecked() && selected_window)
            item.placement = workspace_capture_placement(*selected_window, service.workspace_runs().desktop().monitors);
        for (int i = 0; i < dependencies->topLevelItemCount(); ++i) {
            const auto *row = dependencies->topLevelItem(i);
            draft.items[row->data(0, Qt::UserRole).toInt()].requires_ready = row->checkState(0) == Qt::Checked;
        }
        workspace = std::move(draft);
        dialog.accept();
    });
    select_client();
    return dialog.exec() == QDialog::Accepted;
}
