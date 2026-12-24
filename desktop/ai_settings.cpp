#include <algorithm>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPainter>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QTabBar>
#include <QTreeWidget>

#include "ai_cloud.h"
#include "ai_service.h"
#include "DesktopService.h"
#include "PluginManager.h"
#include "UiHelpers.h"

namespace ai = foradeck::ai;
namespace {
using namespace ui_helpers;
using item_list = QList<QPair<QString, QString>>;

QComboBox *selector(QVBoxLayout *layout, const QString &caption, const QString &name, const item_list &choices) {
    auto *box = new QComboBox;
    box->setObjectName(name);
    box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    box->setMinimumContentsLength(12);
    for (const auto &[id, title] : choices)
        box->addItem(title, id);
    field(layout, caption, box);
    return box;
}

class PermissionDelegate final : public QStyledItemDelegate {
    QTreeWidget &table;
    static constexpr int padding = 8;
    static constexpr int text_flags = int(Qt::AlignVCenter) | Qt::TextWordWrap;

public:
    explicit PermissionDelegate(QTreeWidget *view) : QStyledItemDelegate(view), table(*view) {}

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        if (index.column() != 0)
            return QStyledItemDelegate::sizeHint(option, index);
        const auto width = table.columnWidth(0);
        const auto bounds =
            option.fontMetrics.boundingRect(0, 0, qMax(1, width - 2 * padding), 0, text_flags, index.data().toString());
        return {width, bounds.height() + 2 * padding};
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        if (index.column() == 0) {
            // Some styles elide even wrapped tree labels. Keep the whole permission readable before consent.
            auto background = option;
            initStyleOption(&background, index);
            background.text.clear();
            table.style()->drawControl(QStyle::CE_ItemViewItem, &background, painter, &table);
            const auto color =
                option.state.testFlag(QStyle::State_Selected) ? QPalette::HighlightedText : QPalette::Text;
            painter->save();
            painter->setFont(background.font);
            painter->setPen(background.palette.color(color));
            painter->drawText(option.rect.adjusted(padding, padding, -padding, -padding), text_flags,
                              index.data().toString());
            painter->restore();
            return;
        }
        if (!index.data(Qt::CheckStateRole).isValid()) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }
        QStyleOptionViewItem cell(option);
        initStyleOption(&cell, index);
        const auto checked = cell.checkState == Qt::Checked;
        cell.features &= ~QStyleOptionViewItem::HasCheckIndicator;
        cell.widget->style()->drawControl(QStyle::CE_ItemViewItem, &cell, painter, cell.widget);
        const auto side = std::min(cell.rect.height() - 6, cell.fontMetrics.height() + 2);
        QRect box(0, 0, side, side);
        box.moveCenter(cell.rect.center());
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        const auto accent = cell.palette.color(QPalette::Link);
        painter->setBrush(checked ? accent : cell.palette.color(QPalette::Base));
        painter->setPen(QPen(checked ? accent : cell.palette.color(QPalette::PlaceholderText), 1.5));
        painter->drawRoundedRect(box, 4, 4);
        if (checked) {
            painter->setPen(QPen(accent.lightnessF() > 0.48 ? Qt::black : Qt::white, 2, Qt::SolidLine, Qt::RoundCap,
                                 Qt::RoundJoin));
            const auto corner = box.topLeft();
            const auto middle = corner + QPoint(side * 4 / 10, side * 7 / 10);
            painter->drawLine(corner + QPoint(side / 5, side / 2), middle);
            painter->drawLine(middle, corner + QPoint(side * 8 / 10, side * 3 / 10));
        }
        painter->restore();
    }

    bool editorEvent(QEvent *event, QAbstractItemModel *model, const QStyleOptionViewItem &options,
                     const QModelIndex &index) override {
        if (index.data(Qt::CheckStateRole).isValid() && event->type() == QEvent::MouseButtonRelease &&
            static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton)
            return model->setData(index,
                                  index.data(Qt::CheckStateRole).toInt() == Qt::Checked ? Qt::Unchecked : Qt::Checked,
                                  Qt::CheckStateRole);
        return QStyledItemDelegate::editorEvent(event, model, options, index);
    }
};

class AccessTable final : public QTreeWidget {
public:
    AccessTable(const QStringList &external, const QStringList &direct) {
        setObjectName("ai_permissions");
        setColumnCount(3);
        setHeaderLabels({AiService::tr("Permission"), AiService::tr("Other app"), AiService::tr("Cloud")});
        setAccessibleName(AiService::tr("Choose permissions separately for each connection"));
        setRootIsDecorated(false);
        setAlternatingRowColors(true);
        setWordWrap(true);
        setUniformRowHeights(false);
        setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        setTextElideMode(Qt::ElideNone);
        setItemDelegate(new PermissionDelegate(this));
        setMinimumHeight(265);
        header()->setStretchLastSection(false);
        header()->setSectionResizeMode(0, QHeaderView::Stretch);
        for (int i = 1; i < 3; ++i)
            header()->setSectionResizeMode(i, QHeaderView::ResizeToContents);
        connect(header(), &QHeaderView::sectionResized, this, [this](int column) {
            if (column == 0)
                scheduleDelayedItemsLayout();
        });
        const auto permissions = AiService::permission_labels();
        const QSet<QString> cloud_permissions{"apps.read",         "apps.add",       "apps.edit",
                                              "tags.read",         "tags.edit",      "filters.edit",
                                              "targets.edit",      "launch",         "launch.arguments",
                                              "workspaces.edit",   "scenarios.edit", "automation.edit",
                                              "automation.invoke", "reports",        "usage"};
        for (const auto &[key, text] : permissions) {
            auto *entry = new QTreeWidgetItem(this, {text});
            entry->setData(0, Qt::UserRole, key);
            entry->setToolTip(0, text);
            entry->setCheckState(1, external.contains(key) ? Qt::Checked : Qt::Unchecked);
            if (cloud_permissions.contains(key))
                entry->setCheckState(2, direct.contains(key) ? Qt::Checked : Qt::Unchecked);
            else {
                entry->setText(2, QStringLiteral("—"));
                entry->setTextAlignment(2, Qt::AlignCenter);
                entry->setToolTip(2, AiService::tr("Only available to a connected app."));
            }
            entry->setData(1, Qt::AccessibleTextRole, AiService::tr("Other app") + " · " + text);
            entry->setData(2, Qt::AccessibleTextRole, AiService::tr("Cloud") + " · " + text);
        }
    }

    QStringList selected(int column) const {
        QStringList result;
        for (int i = 0; i < topLevelItemCount(); ++i) {
            const auto *item = topLevelItem(i);
            if (item->checkState(column) == Qt::Checked)
                result.append(item->data(0, Qt::UserRole).toString());
        }
        return result;
    }

    void choose(int column, const QStringList &keys) {
        for (int i = 0; i < topLevelItemCount(); ++i) {
            auto *item = topLevelItem(i);
            if (item->data(column, Qt::CheckStateRole).isValid())
                item->setCheckState(column, keys.contains(item->data(0, Qt::UserRole).toString()) ? Qt::Checked
                                                                                                  : Qt::Unchecked);
        }
    }

protected:
    void keyPressEvent(QKeyEvent *event) override {
        if (currentItem() && (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right)) {
            const int column = std::clamp(currentColumn() + (event->key() == Qt::Key_Left ? -1 : 1),
                                          isColumnHidden(1) ? 2 : 1, isColumnHidden(2) ? 1 : 2);
            setCurrentItem(currentItem(), column);
            return;
        }
        if (currentItem() && event->key() == Qt::Key_Space) {
            if (isColumnHidden(1) || isColumnHidden(2))
                setCurrentItem(currentItem(), isColumnHidden(1) ? 2 : 1);
            if (!currentItem()->data(currentColumn(), Qt::CheckStateRole).isValid())
                return;
        }
        QTreeWidget::keyPressEvent(event);
    }
};
}

QList<QPair<QString, QString>> AiService::permission_labels() {
    return {{"apps.read", AiService::tr("View applications, other names and favorites")},
            {"apps.add", AiService::tr("Add applications")},
            {"apps.edit", AiService::tr("Edit applications, aliases and favorites")},
            {"apps.remove", AiService::tr("Remove applications from the library")},
            {"apps.restore", AiService::tr("Undo the last removal")},
            {"discovery", AiService::tr("Scan for installed applications")},
            {"tags.read", AiService::tr("Read tags")},
            {"tags.edit", AiService::tr("Create, rename and assign tags")},
            {"tags.remove", AiService::tr("Remove tags")},
            {"filters.read", AiService::tr("Read saved filters and queries")},
            {"filters.edit", AiService::tr("Create and edit saved filters")},
            {"filters.remove", AiService::tr("Remove saved filters")},
            {"paths", AiService::tr("Read paths and working folders")},
            {"arguments.read", AiService::tr("Read launch arguments and profiles")},
            {"targets.edit", AiService::tr("Set launch targets and saved parameters")},
            {"launch", AiService::tr("Launch applications")},
            {"launch.arguments", AiService::tr("Supply one-time arguments or a profile")},
            {"shortcuts.read", AiService::tr("Read app and scenario shortcuts")},
            {"shortcuts.edit", AiService::tr("Set app and scenario shortcuts")},
            {"workspaces.read", AiService::tr("View workspaces")},
            {"workspaces.edit", AiService::tr("Create and edit workspaces")},
            {"workspaces.remove", AiService::tr("Remove workspaces")},
            {"workspaces.run", AiService::tr("Run and cancel workspaces")},
            {"scenarios.read", AiService::tr("View scenarios")},
            {"scenarios.edit", AiService::tr("Create and edit scenarios")},
            {"scenarios.remove", AiService::tr("Remove scenarios")},
            {"scenarios.run", AiService::tr("Run and cancel scenarios")},
            {"automation.read", AiService::tr("Read resources, steps and conditions")},
            {"automation.edit", AiService::tr("Set resources, steps and conditions")},
            {"automation.login", AiService::tr("Request playback at sign-in")},
            {"automation.invoke", AiService::tr("Request actions inside applications")},
            {"reports", AiService::tr("View run reports")},
            {"urls", AiService::tr("View web addresses and browser tabs")},
            {"urls.open", AiService::tr("Open web links")},
            {"files.read", AiService::tr("Read saved file names and favorites")},
            {"files.edit", AiService::tr("Save files and edit their details")},
            {"files.remove", AiService::tr("Remove saved file entries")},
            {"files.open", AiService::tr("Open files and folders")},
            {"usage", AiService::tr("Read current CPU and memory usage")},
            {"processes", AiService::tr("View running apps and their windows")},
            {"titles", AiService::tr("Read window titles and control labels")},
            {"history", AiService::tr("Read recent usage history")},
            {"window.activate", AiService::tr("Switch to a window")},
            {"window.close", AiService::tr("Ask a window to close")},
            {"window.terminate", AiService::tr("Request force quit")},
            {"navigate", AiService::tr("Navigate and apply filters")},
            {"settings.read", AiService::tr("Read interface and monitoring preferences")},
            {"settings.edit", AiService::tr("Edit interface and monitoring preferences")},
            {"plugins.read", AiService::tr("Read installed plugins")},
            {"plugins.manage", AiService::tr("Manage plugins and plugin themes")}};
}

QWidget *AiService::settings_page(const ui_context &context, QWidget *) {
    using namespace ui_helpers;
    auto *page = new QWidget;
    page->setProperty("foradeckPluginProtected", true);
    auto *layout = settings_layout(page, tr("Artificial intelligence"));
    auto *ai_service =
        context.window ? context.window->findChild<AiService *>(QString{}, Qt::FindDirectChildrenOnly) : nullptr;
    auto *service = static_cast<DesktopService *>(context.service);
    if (!ai_service || service->safe_mode()) {
        layout->addWidget(label(tr("AI is unavailable in this session.")));
        return page;
    }
    auto *cloud = &ai_service->cloud();
    auto *settings = &service->settings;
    const auto binding = ai::profile_identity(*settings);
    const bool local = settings->value("ai/binding").toString() == binding;
    auto *master = new QCheckBox(tr("Enable AI"));
    master->setObjectName("ai_enabled");
    master->setChecked(local && settings->value("ai/enabled").toBool());
    auto *apply = button(tr("Apply AI settings"));
    apply->setObjectName("ai_apply");
    auto *controls = new AdaptiveToolbar;
    controls->addWidget(master, 1);
    controls->addWidget(apply);
    auto *intro = label(
        tr("Ask what went wrong with a launch or get help organizing your apps. You choose what to share."), "caption");
    intro->setObjectName("ai_intro");
    layout->addWidget(intro);
    layout->addLayout(controls);
    auto *notice = label({}, "caption");
    layout->addWidget(notice);
    auto *tabs = new QTabBar;
    tabs->setObjectName("application_options_tabs");
    tabs->setDrawBase(false);
    tabs->setExpanding(false);
    tabs->setUsesScrollButtons(true);
    auto *pages = new QStackedWidget;
    layout->addWidget(tabs);
    layout->addWidget(pages, 1);
    layout->addStretch(1);
    const auto tab = [=](const QString &title) {
        auto *panel = new QWidget;
        auto *body = new QVBoxLayout(panel);
        body->setContentsMargins(0, 8, 0, 0);
        tabs->addTab(title);
        pages->addWidget(panel);
        return body;
    };
    auto *access = tab(tr("Access"));
    auto *external = new QCheckBox(tr("Connect an assistant from another app"));
    external->setObjectName("ai_mcp");
    external->setChecked(local && settings->value("ai/mcp").toBool());
    auto *direct = new QCheckBox(tr("Ask OpenAI or Claude from Fora.Deck"));
    direct->setObjectName("ai_cloud");
    direct->setChecked(local && settings->value("ai/cloud").toBool());
    auto *table = new AccessTable(local ? settings->value("ai/mcp_grants").toStringList() : QStringList{},
                                  local ? settings->value("ai/cloud_grants").toStringList() : QStringList{});
    const QList<QStringList> presets{{},
                                     {"reports", "usage"},
                                     {"apps.read", "tags.read", "tags.edit"},
                                     {"apps.read", "tags.read", "tags.edit", "reports", "usage"}};
    auto *advanced = button(tr("Choose individual permissions"), "quiet");
    advanced->setObjectName("ai_advanced");
    advanced->setCheckable(true);
    const auto connection_choice = [=](QCheckBox *toggle, int column) {
        access->addWidget(toggle);
        auto *choice = new QComboBox;
        choice->setObjectName(column == 1 ? "ai_external_access" : "ai_cloud_access");
        choice->setAccessibleName(toggle->text() + " · " + tr("Permission"));
        choice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        choice->setMinimumContentsLength(12);
        choice->addItems({column == 1 ? tr("No library or activity access") : tr("Only my question"),
                          tr("Explain launches and system activity"), tr("View apps and manage tags"),
                          tr("Explain launches, check activity and manage tags"), tr("Custom access")});
        const auto sync = [=] {
            const auto selected = table->selected(column);
            const auto match = std::ranges::find(presets, selected);
            const QSignalBlocker blocked(choice);
            choice->setCurrentIndex(static_cast<int>(match - presets.cbegin()));
        };
        sync();
        connect(table, &QTreeWidget::itemChanged, page, sync);
        connect(choice, &QComboBox::currentIndexChanged, page, [=](int index) {
            if (index >= 0 && index < presets.size()) {
                table->choose(column, presets[index]);
            } else {
                advanced->setChecked(true);
                table->setFocus();
            }
        });
        access->addWidget(choice);
        choice->setVisible(toggle->isChecked());
        connect(toggle, &QCheckBox::toggled, choice, &QWidget::setVisible);
    };
    connection_choice(direct, 2);
    connection_choice(external, 1);
    const auto manual = tr("Confirm each change");
    const auto automatic = tr("Automatically approve permitted actions");
    auto *global = selector(access, tr("When should Fora.Deck ask you?"), "ai_default",
                            {{"manual", manual}, {"automatic", automatic}});
    global->setCurrentIndex(local && settings->value("ai/automatic").toBool() ? 1 : 0);
    access->addWidget(label(tr("Removing data and other sensitive actions always require confirmation."), "caption"));
    access->addWidget(advanced, 0, Qt::AlignLeft);
    auto *search = new QLineEdit;
    search->setObjectName("ai_permission_filter");
    search->setPlaceholderText(tr("Find a permission"));
    search->setAccessibleName(search->placeholderText());
    search->setClearButtonEnabled(true);
    const auto filter_permissions = [=] {
        const auto connected = external->isChecked() || direct->isChecked();
        advanced->setVisible(connected);
        if (!connected) {
            advanced->setChecked(false);
            return;
        }
        table->setColumnHidden(1, !external->isChecked());
        table->setColumnHidden(2, !direct->isChecked());
        const auto text = search->text().trimmed();
        for (int i = 0; i < table->topLevelItemCount(); ++i) {
            auto *item = table->topLevelItem(i);
            const auto supported = external->isChecked() || item->data(2, Qt::CheckStateRole).isValid();
            item->setHidden(!supported || !item->text(0).contains(text, Qt::CaseInsensitive));
        }
    };
    connect(search, &QLineEdit::textChanged, table, filter_permissions);
    connect(external, &QCheckBox::toggled, table, filter_permissions);
    connect(direct, &QCheckBox::toggled, table, filter_permissions);
    access->addWidget(search);
    access->addWidget(table, 1);
    search->hide();
    table->hide();
    connect(advanced, &QPushButton::toggled, search, &QWidget::setVisible);
    connect(advanced, &QPushButton::toggled, table, &QWidget::setVisible);
    filter_permissions();
    access->addStretch();

    auto *connection = tab(tr("Connection"));
    connection->addWidget(label(tr("Copy the settings into your assistant’s MCP connections. Confirm the connection in "
                                   "Fora.Deck only if you started it.")));
    auto *copy = button(tr("Copy connection settings"), nullptr, "copy");
    copy->setObjectName("ai_copy_connection");
    auto *show_parameters = button(tr("Show launch options"), "quiet");
    show_parameters->setCheckable(true);
    settings_actions(connection, {copy, show_parameters});
    auto *endpoint = new QLineEdit;
    endpoint->setObjectName("ai_endpoint");
    endpoint->setAccessibleName(tr("Launch options"));
    endpoint->setReadOnly(true);
    endpoint->setPlaceholderText(tr("Apply your settings to connect."));
    connection->addWidget(endpoint);
    endpoint->hide();
    connect(show_parameters, &QPushButton::toggled, endpoint, &QWidget::setVisible);
    connect(copy, &QPushButton::clicked, page, [=] {
        if (ai_service->endpoint().isEmpty())
            return;
        try {
            QApplication::clipboard()->setText(PluginManager::mcp_configuration(ai_service->endpoint()));
            notice->setText(tr("Connection settings copied."));
        } catch (const std::exception &) {
            notice->setText(tr("Could not copy the connection settings."));
        }
        notice->show();
    });
    auto *pair = label({});
    connection->addWidget(pair);
    auto *disconnect = button(tr("Disconnect client"));
    connection->addWidget(disconnect, 0, Qt::AlignLeft);
    connect(disconnect, &QPushButton::clicked, ai_service, &AiService::disconnect_client);
    connection->addWidget(
        label(tr("The other app may share permitted data. Copy new settings after restarting or changing access."),
              "caption"));
    connection->addStretch(1);
    auto *provider = tab(tr("Provider"));
    auto *vendor = selector(provider, tr("Cloud provider"), "ai_provider",
                            {{"openai", "OpenAI"}, {"anthropic", "Anthropic (Claude)"}});
    vendor->setCurrentIndex(settings->value("ai/provider").toString() == "anthropic" ? 1 : 0);
    auto *model = new QLineEdit;
    model->setMaxLength(128);
    model->setObjectName("ai_model");
    model->setPlaceholderText(tr("Enter the model name from your provider"));
    model->setText(settings->value("ai/model").toString());
    auto *models = selector(provider, tr("Model"), "ai_models", {});
    const auto load_models = [=] {
        const QSignalBlocker blocked(models);
        models->clear();
        models->addItem(tr("Choose a model"), "");
        if (vendor->currentData() == "anthropic") {
            models->addItem("Claude Haiku 5.5", "claude-haiku-5-5");
            models->addItem("Claude Sonnet 5.6", "claude-sonnet-5-6");
            models->addItem("Claude Opus 5.6", "claude-opus-5-6");
        } else {
            models->addItem("GPT-5.4 mini", "gpt-5.4-mini");
            models->addItem("GPT-6 Luna", "gpt-6-luna");
            models->addItem("GPT-6.2 Sol", "gpt-6.2-sol");
            models->addItem("GPT-6.3 Astra", "gpt-6.3-astra");
        }
        models->addItem(tr("Enter another model…"));
        const auto chosen = models->findData(model->text());
        models->setCurrentIndex(chosen < 0 ? models->count() - 1 : chosen);
        model->setVisible(chosen < 0);
    };
    load_models();
    model->setAccessibleName(tr("Enter another model…"));
    provider->addWidget(model);
    connect(models, &QComboBox::currentIndexChanged, page, [=] {
        const bool custom = !models->currentData().isValid();
        model->setVisible(custom);
        model->setText(models->currentData().toString());
        if (custom)
            model->setFocus();
    });
    auto *mode = selector(provider, tr("Confirmation for this model"), "ai_override",
                          {{"inherit", tr("Use the default")}, {"manual", manual}, {"automatic", automatic}});
    auto *key = new QLineEdit;
    key->setObjectName("ai_key");
    key->setMaxLength(2048);
    key->setEchoMode(QLineEdit::Password);
    key->setInputMethodHints(Qt::ImhHiddenText | Qt::ImhNoPredictiveText | Qt::ImhSensitiveData);
    field(provider, tr("Personal API key"), key);
    provider->addWidget(
        label(tr("Your key stays in the system credential store. The provider may charge for tests and requests."),
              "caption"));
    auto *save_key = button(tr("Save or replace key"));
    auto *remove_key = button(tr("Delete key"), "danger");
    auto *test = button(tr("Test connection"));
    test->setObjectName("ai_test");
    settings_actions(provider, {save_key, remove_key, test});
    provider->addStretch(1);
    const auto refresh_mode = [=] {
        const auto id = ai::model_key(vendor->currentData().toString(), model->text().trimmed());
        const auto bound = settings->value("ai/binding").toString() == binding;
        mode->setCurrentIndex(bound ? qMax(0, mode->findData(settings->value(id).toString())) : 0);
    };
    refresh_mode();
    connect(model, &QLineEdit::textChanged, page, refresh_mode);
    connect(vendor, &QComboBox::currentIndexChanged, page, [=] {
        key->clear();
        model->clear();
        load_models();
        refresh_mode();
    });
    connect(save_key, &QPushButton::clicked, page, [=] {
        cloud->save_key(vendor->currentData().toString(), key->text().trimmed());
        key->clear();
    });
    connect(remove_key, &QPushButton::clicked, page, [=] {
        const auto name = vendor->currentData().toString();
        QMessageBox prompt(QMessageBox::Question, tr("Delete API key"),
                           tr("Remove the %1 key from this profile's system credential store?").arg(name),
                           QMessageBox::Yes | QMessageBox::Cancel, page);
        prompt.setProperty("foradeckPluginProtected", true);
        prompt.setDefaultButton(QMessageBox::Cancel);
        if (prompt.exec() == QMessageBox::Yes) {
            key->clear();
            cloud->delete_key(name);
        }
    });
    auto *events = tab(tr("Automatic help"));
    events->addWidget(
        label(tr("When should AI offer an explanation? These requests can cost money and never change your library.")));
    auto *failure = new QCheckBox(tr("Failed or partial workspace run"));
    auto *cpu = new QCheckBox(tr("CPU at 85% or more for 20 seconds"));
    auto *scan = new QCheckBox(tr("New applications after a scan"));
    const QList<QPair<QString, QCheckBox *>> event_controls{
        {"failure", failure}, {"high_cpu", cpu}, {"new_apps", scan}};
    for (const auto &[id, box] : event_controls) {
        box->setObjectName("ai_event_" + id);
        box->setChecked(local && settings->value("ai/events/" + id).toBool());
        events->addWidget(box);
    }
    auto *budget = new QSpinBox;
    budget->setRange(1, 500);
    budget->setObjectName("ai_daily_limit");
    budget->setValue(settings->value("ai/daily_limit", 20).toInt());
    field(events, tr("Requests per day, including your own"), budget);
    events->addWidget(
        label(tr("At most once per minute and once per period of high load. This limit counts requests, not charges."),
              "caption"));
    events->addStretch();

    auto *ask = tab(tr("Ask"));
    auto *task = selector(ask, tr("Send to the selected provider"), "ai_task",
                          {{"question", tr("Only my question")},
                           {"tags", tr("Suggest tags for selected applications")},
                           {"report", tr("Explain the last workspace run")},
                           {"usage", tr("Explain current system usage")},
                           {"task", tr("Propose actions using selected applications")}});
    auto *selection = label({}, "caption");
    ask->addWidget(selection);
    auto *prompt = new QPlainTextEdit;
    prompt->setObjectName("ai_prompt");
    prompt->setPlaceholderText(tr("Describe the task. Do not enter passwords, keys or private messages."));
    prompt->setMaximumHeight(120);
    field(ask, tr("Your request"), prompt);
    auto *send = button(tr("Send request"), "primary");
    send->setObjectName("ai_send");
    auto *cancel = button(tr("Cancel request"));
    cancel->setObjectName("ai_cancel");
    settings_actions(ask, {send, cancel});
    auto *output = new QPlainTextEdit;
    output->setObjectName("ai_result");
    output->setReadOnly(true);
    output->setMinimumHeight(120);
    field(ask, tr("Answer and changes"), output);
    auto *log = tab(tr("Activity"));
    auto *activity = new QPlainTextEdit;
    activity->setReadOnly(true);
    field(log, tr("Recent actions"), activity);
    auto *payload = new QPlainTextEdit;
    payload->setObjectName("ai_payload");
    payload->setReadOnly(true);
    payload->setAccessibleName(tr("Last request without your key"));
    auto *show_payload = button(tr("Show what was sent"), "quiet");
    show_payload->setCheckable(true);
    log->addWidget(show_payload, 0, Qt::AlignLeft);
    log->addWidget(payload);
    payload->hide();
    connect(show_payload, &QPushButton::toggled, payload, &QWidget::setVisible);
    connect(tabs, &QTabBar::currentChanged, pages, &QStackedWidget::setCurrentIndex);
    const auto values = [=] {
        const auto name = vendor->currentData().toString();
        const auto selected = model->text().trimmed();
        QVariantMap data{{"ai/enabled", master->isChecked()},
                         {"ai/binding", binding},
                         {"ai/mcp", external->isChecked()},
                         {"ai/cloud", direct->isChecked()},
                         {"ai/automatic", global->currentIndex() == 1},
                         {"ai/mcp_grants", table->selected(1)},
                         {"ai/cloud_grants", table->selected(2)},
                         {"ai/provider", name},
                         {"ai/model", selected},
                         {"ai/daily_limit", budget->value()}};
        if (!selected.isEmpty())
            data.insert(ai::model_key(name, selected), mode->currentData());
        for (const auto &[id, box] : event_controls)
            data.insert("ai/events/" + id, box->isChecked());
        return data;
    };
    page->setProperty("ai_original", values());
    const auto refresh = [=] {
        const auto preferences = values();
        const auto enabled = master->isChecked();
        layout->setStretch(layout->count() - 1, enabled ? 0 : 1);
        tabs->setVisible(enabled);
        pages->setVisible(enabled);
        tabs->setTabVisible(1, external->isChecked());
        for (const int index : {2, 3, 4})
            tabs->setTabVisible(index, direct->isChecked());
        if (!tabs->isTabVisible(tabs->currentIndex()))
            tabs->setCurrentIndex(0);
        const auto dirty = preferences != page->property("ai_original").toMap();
        page->setProperty("ai_changes", dirty ? preferences : QVariantMap{});
        const bool valid_model = ai::valid_model(model->text().trimmed());
        const auto valid =
            valid_model || (model->text().trimmed().isEmpty() && (!direct->isChecked() || !master->isChecked()));
        page->setProperty("ai_invalid", dirty && !valid);
        apply->setVisible(enabled && dirty);
        apply->setEnabled(dirty && valid && !service->profile_busy() && !service->restart_required());
        const bool direct_ready =
            !dirty && valid && direct->isChecked() && master->isChecked() && !cloud->busy() && key->text().isEmpty();
        send->setEnabled(direct_ready);
        test->setEnabled(direct_ready);
        cancel->setVisible(cloud->busy() && !cloud->store_busy());
        save_key->setEnabled(!key->text().trimmed().isEmpty() && !cloud->busy());
        remove_key->setEnabled(!cloud->busy());
        if (!valid)
            notice->setText(tr("Choose a model on the Provider tab."));
        else if (dirty)
            notice->setText(tr("Apply these settings before making a request."));
        else
            notice->setText(cloud->status().section('\n', 0, 0).left(160));
        const auto address = ai_service->endpoint();
        copy->setEnabled(!address.isEmpty() && !dirty);
        show_payload->setVisible(!cloud->last_payload().isEmpty());
        if (cloud->last_payload().isEmpty())
            show_payload->setChecked(false);
        notice->setVisible(enabled && !notice->text().isEmpty());
        if (address != endpoint->property("connection").toString()) {
            endpoint->setProperty("connection", address);
            endpoint->setText(address.isEmpty() ? QString{} : "--mcp --connect " + address);
        }
        pair->setText(ai_service->paired() ? tr("A client is connected.") : tr("No client connected."));
        disconnect->setVisible(ai_service->paired());
        if (output->toPlainText() != cloud->status())
            output->setPlainText(cloud->status());
        activity->setPlaceholderText(tr("No actions yet."));
        activity->setPlainText(ai_service->activity().join("\n\n"));
        if (payload->toPlainText() != cloud->last_payload())
            payload->setPlainText(cloud->last_payload());
    };
    const auto show_selection = [=] {
        const auto kind = task->currentData().toString();
        auto ids = service->selections();
        if (ids.isEmpty() && service->selection())
            ids.append(service->selection());
        QStringList names;
        for (const auto id : ids)
            if (const auto *app = service->model.find(id))
                names.append(app->name);
        selection->setText(kind == "tags" || kind == "task"
                               ? tr("Selected applications (%1): %2").arg(names.size()).arg(names.join(", "))
                           : kind == "report" ? tr("The report excludes application names, URLs and window titles.")
                           : kind == "usage"  ? tr("Only aggregate measurements will be sent.")
                                              : tr("No catalog or monitoring data will be included."));
    };
    connect(task, &QComboBox::currentIndexChanged, page, show_selection);
    connect(service, &DesktopService::selections_changed, page, show_selection);
    connect(service, &DesktopService::selection_changed, page, show_selection);
    show_selection();
    connect(master, &QCheckBox::toggled, page, [=](bool enabled) {
        if (!enabled && settings->value("ai/enabled").toBool()) {
            settings->setValue("ai/enabled", false);
            settings->sync();
            ai_service->reload();
            auto stored = page->property("ai_original").toMap();
            stored.insert("ai/enabled", false);
            page->setProperty("ai_original", stored);
        }
        refresh();
    });
    for (auto *box : {external, direct, failure, cpu, scan})
        connect(box, &QCheckBox::toggled, page, refresh);
    for (auto *box : {vendor, mode, global})
        connect(box, &QComboBox::currentIndexChanged, page, refresh);
    connect(budget, &QSpinBox::valueChanged, page, refresh);
    connect(table, &QTreeWidget::itemChanged, page, refresh);
    connect(key, &QLineEdit::textChanged, page, refresh);
    connect(model, &QLineEdit::textChanged, page, refresh);
    connect(service, &DesktopService::profile_state_changed, page, refresh);
    connect(ai_service, &AiService::changed, page, refresh);
    connect(cloud, &AiCloud::changed, page, refresh);
    connect(apply, &QPushButton::clicked, page, [=] {
        const auto data = values();
        for (auto it = data.cbegin(); it != data.cend(); ++it)
            settings->setValue(it.key(), it.value());
        settings->sync();
        if (settings->status() != QSettings::NoError) {
            settings->setValue("ai/enabled", false);
            master->setChecked(false);
            ai_service->reload();
            notice->setText(tr("Settings could not be saved. AI has been turned off."));
            notice->show();
            return;
        }
        page->setProperty("ai_original", data);
        ai_service->reload();
        refresh();
        notice->setText(tr("AI settings applied."));
        notice->show();
    });
    connect(send, &QPushButton::clicked, page,
            [=] { cloud->ask(task->currentData().toString(), prompt->toPlainText()); });
    connect(test, &QPushButton::clicked, page, [=] { cloud->ask("test"); });
    connect(cancel, &QPushButton::clicked, cloud, &AiCloud::cancel);
    refresh();
    if (master->isChecked() && direct->isChecked())
        tabs->setCurrentIndex(4);
    return page;
}
