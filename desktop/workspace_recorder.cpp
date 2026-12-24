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
    ui_helpers::prepare_dialog(&dialog, context, {690, 660}, {360, 380});
    const auto recording_height = dialog.height();
    auto *outer = new QVBoxLayout(&dialog);
    auto *state = label({}, "subheading");
    state->setObjectName("automation_state");
    outer->addWidget(state);
    auto *guide = label({});
    guide->setObjectName("automation_guide");
    outer->addWidget(guide);
    auto *body = new QWidget;
    auto *layout = new QVBoxLayout(body);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);
    outer->addWidget(ui_helpers::scroll(body), 1);
    auto *client = new QComboBox;
    client->setObjectName("automation_client");
    auto *client_field = new QWidget;
    auto *client_layout = new QVBoxLayout(client_field);
    client_layout->setContentsMargins(0, 0, 0, 0);
    field(client_layout, QCoreApplication::translate("Automation", "Application to connect with"), client);
    layout->addWidget(client_field);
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
    auto *manual = new QCheckBox(QCoreApplication::translate("Automation", "I will confirm the connection each time"));
    manual->setObjectName("automation_manual");
#ifdef Q_OS_WIN
    const bool interactive = QGuiApplication::platformName() == "windows";
#else
    const bool interactive = false;
#endif
    layout->addWidget(manual);
    manual->setVisible(interactive);
    layout->addWidget(label(QCoreApplication::translate(
                                "Automation", "Only the items you choose are recorded. No screenshots or keystrokes "
                                              "are saved. Never select private messages, passwords or codes."),
                            "muted"));
    auto *open = button(QCoreApplication::translate("Automation", "Open application now"), nullptr, "play");
    layout->addWidget(open, 0, Qt::AlignLeft);
    auto *automatic = new QWidget;
    auto *automatic_layout = new QVBoxLayout(automatic);
    automatic_layout->setContentsMargins(0, 0, 0, 0);
    auto *action = button(QCoreApplication::translate("Automation", "1. Choose button"));
    auto *idle = button(QCoreApplication::translate("Automation", "2. Before connecting"));
    auto *ready = button(QCoreApplication::translate("Automation", "3. After connecting"));
    settings_actions(automatic_layout, {action, idle, ready});
    auto *selectors = label({});
    selectors->setObjectName("automation_selection");
    automatic_layout->addWidget(selectors);
    layout->addWidget(automatic);
    auto *following = new QWidget;
    auto *following_layout = new QVBoxLayout(following);
    following_layout->setContentsMargins(0, 0, 0, 0);
    ui_helpers::settings_section(following_layout,
                                 QCoreApplication::translate("Automation", "What should open after connecting?"));
    auto *dependencies = new QTreeWidget;
    dependencies->setObjectName("automation_dependencies");
    dependencies->setAccessibleName(
        QCoreApplication::translate("Automation", "Wait for a connection before opening these items"));
    dependencies->setRootIsDecorated(false);
    dependencies->setHeaderHidden(true);
    auto *wait_hint =
        label(QCoreApplication::translate(
                  "Automation", "Only checked items will wait. Unchecked items can open even if the connection fails."),
              "muted");
    following_layout->addWidget(wait_hint);
    following_layout->addWidget(dependencies);
    auto *add = new QComboBox;
    add->addItems(
        {QCoreApplication::translate("Workspaces", "Application"), QCoreApplication::translate("Workspaces", "File"),
         QCoreApplication::translate("Workspaces", "Folder"), QCoreApplication::translate("Workspaces", "Link"),
         QCoreApplication::translate("Workspaces", "Browser set")});
    add->setAccessibleName(QCoreApplication::translate("Automation", "What to add"));
    auto *include = button(QCoreApplication::translate("Automation", "Add to list"), nullptr, "add");
    auto *add_row = new ui_helpers::AdaptiveToolbar;
    add_row->addWidget(add);
    add_row->addWidget(include);
    following_layout->addLayout(add_row);
    following_layout->addWidget(label(
        QCoreApplication::translate(
            "Automation",
            "If your browser restores tabs, include the whole profile. This rule only affects what Fora.Deck opens."),
        "muted"));
    layout->addWidget(following);
    auto *options = button(QCoreApplication::translate("Automation", "More options"), "quiet", "settings");
    options->setObjectName("automation_options");
    options->setCheckable(true);
    layout->addWidget(options, 0, Qt::AlignLeft);
    auto *advanced = new QWidget;
    auto *advanced_layout = new QVBoxLayout(advanced);
    advanced_layout->setContentsMargins(0, 0, 0, 0);
    auto *timeout = new QSpinBox;
    timeout->setRange(1, 600);
    timeout->setObjectName("automation_timeout");
    field(advanced_layout, QCoreApplication::translate("Automation", "How long to wait, in seconds"), timeout);
    auto *automatic_options = new QWidget;
    auto *fields = new QVBoxLayout(automatic_options);
    fields->setContentsMargins(0, 0, 0, 0);
    auto *ready_text = new QLineEdit;
    ready_text->setObjectName("automation_ready");
    ready_text->setMaxLength(128);
    field(fields,
          QCoreApplication::translate("Automation", "Text shown when connected (you can enter it instead of step 3)"),
          ready_text);
    auto *placement = new QCheckBox(QCoreApplication::translate("Automation", "Remember the window position"));
    fields->addWidget(placement);
    advanced_layout->addWidget(automatic_options);
    advanced->hide();
    layout->addWidget(advanced);
    auto *clear = button(QCoreApplication::translate("Automation", "Stop waiting for a connection"), "quiet", "trash");
    layout->addWidget(clear, 0, Qt::AlignLeft);
    layout->addStretch();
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
    const auto instructions = [&]() -> QString {
        if (paused)
            return QCoreApplication::translate("Automation",
                                               "Resume to continue choosing items. Cancel to discard this recording.");
        if (!interactive && !recording)
            return QCoreApplication::translate("Automation",
                                               "Here you’ll confirm the connection yourself. To record a button, "
                                               "open Fora.Deck on a Windows desktop.");
        if (manual->isChecked())
            return QCoreApplication::translate("Automation",
                                               "Each time you run this workspace, connect in the application and "
                                               "confirm here. Only then will the checked items open.");
        if (!recording)
            return QCoreApplication::translate(
                "Automation",
                "Choose the application you use to connect. Next, show Fora.Deck how to tell when you’re connected.");
        if (rule.button.label.isEmpty())
            return QCoreApplication::translate(
                       "Automation",
                       "Open one window of “%1”. Choose step 1 and point to its connect button without clicking.")
                .arg(client->currentText());
        if (rule.status.label.isEmpty())
            return QCoreApplication::translate(
                "Automation", "Before connecting, choose step 2 and point to the text that shows you’re offline.");
        if (ready_text->text().trimmed().isEmpty() || ready_text->text() == rule.status.label)
            return QCoreApplication::translate("Automation", "Click “%1” in the application. Once connected, choose "
                                                             "step 3 and point to the same status again.")
                .arg(rule.button.label);
        return QCoreApplication::translate(
            "Automation", "Check the button and both messages. Add what should open next, then finish recording.");
    };
    const auto sync = [&] {
        const auto active = recording && !paused && !picking;
        const auto automatic_mode = !manual->isChecked();
        const auto has_items = dependencies->topLevelItemCount() > 0;
        state->setText(
            !recording ? QCoreApplication::translate("Automation", "How should Fora.Deck check the connection?")
            : paused   ? QCoreApplication::translate("Automation", "Recording paused")
                       : QCoreApplication::translate("Automation", "Recording · %1").arg(client->currentText()));
        if (!picking)
            guide->setText(instructions());
        start->setVisible(!recording);
        client_field->setVisible(!recording);
        manual->setEnabled(interactive && (!recording || active));
        automatic->setVisible(automatic_mode && (recording || !rule.button.label.isEmpty()));
        automatic->setEnabled(!recording || active);
        action->setVisible(recording);
        idle->setVisible(recording);
        ready->setVisible(recording);
        idle->setEnabled(!rule.button.label.isEmpty());
        ready->setEnabled(!rule.status.label.isEmpty());
        open->setVisible(recording);
        open->setEnabled(active);
        following->setVisible(recording || has_items);
        wait_hint->setVisible(has_items);
        dependencies->setVisible(has_items);
        dependencies->setFixedHeight(
            appearance::scaled(service.settings, qBound(48, 40 * dependencies->topLevelItemCount() + 8, 128)));
        dependencies->setEnabled(active);
        include->setVisible(recording);
        add->setVisible(recording);
        include->setEnabled(active && draft.items.size() < foradeck::workspace_item_limit);
        add->setEnabled(include->isEnabled());
        options->setEnabled(!recording || active);
        advanced->setEnabled(!recording || active);
        automatic_options->setVisible(recording && automatic_mode);
        placement->setVisible(service.workspace_runs().desktop().can_place);
        placement->setEnabled(selected_window.has_value());
        clear->setVisible(existing >= 0 && !recording);
        pause->setVisible(recording);
        pause->setText(paused ? QCoreApplication::translate("Automation", "Resume")
                              : QCoreApplication::translate("Automation", "Pause"));
        stop->setVisible(recording);
        const auto complete = !rule.button.label.isEmpty() && !rule.status.label.isEmpty() &&
                              !ready_text->text().trimmed().isEmpty() && ready_text->text() != rule.status.label;
        stop->setEnabled(!picking && (!automatic_mode || complete));
        QStringList selected;
        if (!rule.button.label.isEmpty())
            selected << QCoreApplication::translate("Automation", "Button “%1”").arg(rule.button.label);
        if (!rule.status.label.isEmpty())
            selected << QCoreApplication::translate("Automation", "Before “%1”").arg(rule.status.label);
        if (!ready_text->text().isEmpty())
            selected << QCoreApplication::translate("Automation", "After “%1”").arg(ready_text->text());
        selectors->setText(selected.join(QStringLiteral("  ·  ")));
        selectors->setVisible(!selected.isEmpty());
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
    QObject::connect(manual, &QCheckBox::toggled, &dialog, [&] {
        note->clear();
        sync();
    });
    QObject::connect(options, &QPushButton::toggled, advanced, &QWidget::setVisible);
    QObject::connect(ready_text, &QLineEdit::textChanged, &dialog, sync);
    QObject::connect(start, &QPushButton::clicked, &dialog, [&] {
        recording = true;
        note->clear();
        sync();
        if (!dialog.isMaximized() && dialog.height() < recording_height) {
            const auto extra = recording_height - dialog.height();
            const auto top = dialog.screen()->availableGeometry().top();
            dialog.resize(dialog.width(), recording_height);
            dialog.move(dialog.x(), qMax(top, dialog.y() - extra / 2));
        }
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
        note->setText(request ? QCoreApplication::translate("Automation", "Check that the application opened.")
                              : QCoreApplication::translate("Automation",
                                                            "Couldn’t open the application. Try opening it yourself."));
    });
    const auto pick = [&](const pick_target target) {
        const auto *app = service.model.find(draft.items[source()].application_id);
        if (!app || !recording || paused || picking)
            return;
        const auto token = ++generation;
        picking = true;
        sync();
        note->clear();
        const auto countdown = [&, token, target](int seconds) {
            if (token != generation)
                return;
            guide->setText((target == pick_target::button
                                ? QCoreApplication::translate(
                                      "Automation", "Point to the connect button. Keep the pointer there for %1 s.")
                                : QCoreApplication::translate(
                                      "Automation", "Point to the connection status. Keep the pointer there for %1 s."))
                               .arg(seconds));
        };
        countdown(4);
        for (int elapsed = 1; elapsed < 4; ++elapsed)
            QTimer::singleShot(1000 * elapsed, Qt::PreciseTimer, &dialog,
                               [countdown, elapsed] { countdown(4 - elapsed); });
        QTimer::singleShot(4000, Qt::PreciseTimer, &dialog, [&, token, target, app = *app] {
            if (token != generation)
                return;
            guide->setText(QCoreApplication::translate("Automation", "Checking your selection…"));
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
                                            "Automation",
                                            "Choose an item in the same window, or confirm the connection yourself.")
                                      : issue);
                } else if (target == pick_target::ready && !same_indicator(picked->control, rule.status)) {
                    note->setText(QCoreApplication::translate("Automation",
                                                              "Point to the same text you chose before connecting."));
                } else if (target == pick_target::ready && picked->control.label == rule.status.label) {
                    note->setText(QCoreApplication::translate(
                        "Automation", "The text hasn’t changed. Wait until you’re connected, then try step 3 again."));
                } else {
                    selected_window = picked->window;
                    rule.application_key = workspace_application_key(picked->window.executable);
                    rule.window_class = picked->window_class;
                    rule.window_id = picked->window_id;
                    if (target == pick_target::button)
                        rule.button = picked->control;
                    else if (target == pick_target::disconnected) {
                        if (!rule.status.label.isEmpty() && !same_indicator(rule.status, picked->control))
                            ready_text->clear();
                        rule.status = picked->control;
                    } else
                        ready_text->setText(picked->control.label);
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
                &dialog, QCoreApplication::translate("Automation", "Remove the connection check?"),
                QCoreApplication::translate(
                    "Automation", "Everything in this workspace will open without waiting for the connection.")))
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
                "Automation", "Choose the button and the two different messages shown before and after connecting."));
            return;
        }
        for (int i = 0; i < draft.items.size(); ++i) {
            if (draft.items[i].requires_ready && i <= source()) {
                note->setText(QCoreApplication::translate(
                    "Automation", "Move the connection application before all items that should wait for it."));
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
    if (existing < 0 && dependencies->topLevelItemCount() == 0)
        dialog.resize(dialog.width(), qMin(recording_height, appearance::scaled(service.settings, 410)));
    return dialog.exec() == QDialog::Accepted;
}
