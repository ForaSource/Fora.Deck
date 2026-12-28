#include <algorithm>
#include <memory>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QHeaderView>
#include <QImage>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPainter>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QTabBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextTable>
#include <QTreeWidget>

#include "ai_cloud.h"
#include "ai_service.h"
#include "DesktopService.h"
#include "NotificationBanner.h"
#include "PluginManager.h"
#include "ProfileSettings.h"
#include "UiHelpers.h"

namespace ai = foradeck::ai;
namespace {
using namespace ui_helpers;
using item_list = QList<QPair<QString, QString>>;

class AnswerDocument final : public QTextDocument {
    QTextEdit &view;
    QString previous;
    QString previous_markdown;

    // A provider reply cannot request files or network resources, even while Markdown is being parsed.
    QVariant loadResource(int, const QUrl &) override {
        QImage placeholder(1, 1, QImage::Format_ARGB32_Premultiplied);
        placeholder.fill(Qt::transparent);
        return placeholder;
    }

    void format_answer() {
        auto shade = view.palette().color(QPalette::Text);
        shade.setAlpha(18);
        const auto padding = qMax(4, view.fontMetrics().height() / 3);
        for (auto *frame : rootFrame()->childFrames()) {
            auto *table = qobject_cast<QTextTable *>(frame);
            if (!table)
                continue;
            auto style = table->format();
            style.setWidth(QTextLength(QTextLength::PercentageLength, 100));
            style.setTopMargin(padding);
            style.setCellPadding(padding);
            style.setCellSpacing(0);
            style.setBorderCollapse(true);
            style.setBorder(1);
            style.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
            style.setBorderBrush(view.palette().color(QPalette::PlaceholderText));
            table->setFormat(style);
            for (int column = 0; column < table->columns(); ++column) {
                auto cell = table->cellAt(0, column);
                auto header = cell.format();
                header.setBackground(shade);
                cell.setFormat(header);
                // Qt may insert an empty paragraph in the first header cell after a quote.
                auto cursor = cell.firstCursorPosition();
                if (cursor.block().text().isEmpty() && cursor.position() < cell.lastPosition())
                    cursor.deleteChar();
                auto block = cursor.blockFormat();
                block.setTopMargin(0);
                block.setBottomMargin(0);
                cursor.setBlockFormat(block);
                cursor.setPosition(cell.lastPosition(), QTextCursor::KeepAnchor);
                QTextCharFormat bold;
                bold.setFontWeight(QFont::Bold);
                cursor.mergeCharFormat(bold);
            }
        }

        QList<QTextCursor> links;
        for (auto block = begin(); block.isValid(); block = block.next()) {
            auto style = block.blockFormat();
            QTextCursor cursor(block);
            if (style.hasProperty(QTextFormat::BlockCodeFence) || style.hasProperty(QTextFormat::BlockCodeLanguage)) {
                cursor.setBlockFormat(QTextBlockFormat{});
                cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
                cursor.setCharFormat(QTextCharFormat{});
            } else if (style.intProperty(QTextFormat::BlockQuoteLevel) > 0) {
                auto quote = view.palette().color(QPalette::Link);
                quote.setAlpha(28);
                style.setLeftMargin(padding * 3);
                style.setTopMargin(padding);
                style.setBottomMargin(padding);
                style.setBackground(quote);
                cursor.setBlockFormat(style);
            }
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                const auto fragment = it.fragment();
                const auto format = fragment.charFormat();
                if (!format.isAnchor() && !format.isImageFormat())
                    continue;
                cursor.setPosition(fragment.position());
                cursor.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
                links.append(cursor);
            }
        }
        // Keep readable captions but strip image objects and link targets before layout or copying.
        for (auto &cursor : links) {
            auto format = cursor.charFormat();
            if (format.isImageFormat()) {
                const auto caption = format.stringProperty(QTextFormat::ImageAltText);
                cursor.removeSelectedText();
                cursor.insertText(caption, QTextCharFormat{});
            } else {
                format.setAnchor(false);
                format.clearProperty(QTextFormat::AnchorHref);
                format.clearProperty(QTextFormat::AnchorName);
                format.clearProperty(QTextFormat::TextToolTip);
                format.clearProperty(QTextFormat::TextUnderlineStyle);
                format.clearForeground();
                cursor.setCharFormat(format);
            }
        }
    }

public:
    explicit AnswerDocument(QTextEdit *editor) : QTextDocument(editor), view(*editor) {
        setUndoRedoEnabled(false);
        setDefaultFont(editor->font());
        editor->setDocument(this);
    }

    void display(const QString &answer, const QString &markdown) {
        if (answer == previous && markdown == previous_markdown)
            return;
        previous = answer;
        previous_markdown = markdown;
        if (markdown.isEmpty() || !answer.startsWith(markdown)) {
            view.setPlainText(answer);
            return;
        }
        setLayoutEnabled(false);
        setMarkdown(markdown, MarkdownFeatures{MarkdownDialectGitHub, MarkdownNoHTML});
        format_answer();
        if (answer.size() > markdown.size()) {
            // Local action outcomes must never become part of a provider's list, quote or code fence.
            QTextCursor cursor(this);
            cursor.movePosition(QTextCursor::End);
            cursor.insertBlock(QTextBlockFormat{}, QTextCharFormat{});
            auto local = answer.sliced(markdown.size());
            if (local.startsWith('\n'))
                local.remove(0, 1);
            cursor.insertText(local, QTextCharFormat{});
        }
        setLayoutEnabled(true);
        view.moveCursor(QTextCursor::Start);
    }
};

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
        const QSet<QString> cloud_permissions{
            "apps.read",    "apps.add", "apps.edit",        "tags.read",       "tags.edit",       "filters.edit",
            "targets.edit", "launch",   "launch.arguments", "workspaces.edit", "automation.edit", "automation.invoke",
            "reports",      "usage"};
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
            {"usage", AiService::tr("Read current CPU and memory usage and process count")},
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

QWidget *AiService::dialog(const ui_context &context, QWidget *parent) {
    using namespace ui_helpers;
    auto *window = new QDialog(parent);
    window->setWindowTitle(tr("Artificial intelligence"));
    const auto fit = [window, context](bool enabled) {
        const auto center = window->frameGeometry().center();
        if (enabled)
            prepare_dialog(window, context, {780, 700}, {460, 420});
        else
            prepare_dialog(window, context, {530, 155}, {360, 140});
        if (window->isVisible()) {
            const auto bounds = window->screen()->availableGeometry();
            const auto frame = window->frameGeometry();
            const int x = qBound(bounds.left(), center.x() - frame.width() / 2,
                                 qMax(bounds.left(), bounds.right() - frame.width() + 1));
            const int y = qBound(bounds.top(), center.y() - frame.height() / 2,
                                 qMax(bounds.top(), bounds.bottom() - frame.height() + 1));
            window->move(x, y);
        }
    };
    window->setProperty("fit_content", true);
    auto *root = new QVBoxLayout(window);
    root->setContentsMargins(14, 14, 14, 14);
    auto *page = new QFrame;
    page->setObjectName("ai_controls");
    // Let popup themes style the window, while keeping credentials and consent on the trusted surface.
    page->setProperty("foradeckPluginProtected", true);
    page->setProperty("card", true);
    root->addWidget(page);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(18, 14, 18, 14);
    layout->setSpacing(10);
    auto *ai_service =
        context.window ? context.window->findChild<AiService *>(QString{}, Qt::FindDirectChildrenOnly) : nullptr;
    auto *service = static_cast<DesktopService *>(context.service);
    if (!ai_service || service->safe_mode()) {
        layout->addWidget(label(tr("AI is unavailable in this session.")));
        fit(false);
        return window;
    }
    auto *cloud = &ai_service->cloud();
    auto *settings = &service->settings;
    const auto binding = ai::profile_identity(*settings);
    const bool local = settings->value("ai/binding").toString() == binding;
    auto *master = new QCheckBox(tr("Enable AI"));
    master->setObjectName("ai_enabled");
    master->setChecked(local && !settings->property(ai::disable_pending).toBool() &&
                       settings->value("ai/enabled").toBool());
    master->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    auto *apply = button(tr("Apply AI settings"), "primary");
    apply->setObjectName("ai_apply");
    auto *cancel = button(tr("Cancel request"));
    cancel->setObjectName("ai_cancel");
    auto *controls = new AdaptiveToolbar;
    controls->addWidget(master, 1);
    controls->addWidget(cancel);
    controls->addWidget(apply);
    auto *intro = label(
        tr("Ask what went wrong with a launch or get help organizing your apps. You choose what to share."), "caption");
    intro->setObjectName("ai_intro");
    layout->addWidget(intro);
    layout->addLayout(controls);
    auto *banner = new NotificationBanner(*settings);
    banner->setObjectName("ai_banner");
    ai_service->banner = banner;
    connect(service, &DesktopService::appearance_changed, banner, &NotificationBanner::refresh_appearance);
    layout->addWidget(banner);
    auto *notice = label({});
    notice->setObjectName("ai_status");
    notice->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(notice);
    auto *tabs = new QTabBar;
    tabs->setObjectName("application_options_tabs");
    tabs->setProperty("section_tabs", true);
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
        pages->addWidget(scroll(panel));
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
    copy->setIcon(
        appearance::icon("copy", copy->palette().color(QPalette::PlaceholderText), appearance::icon_state::builtin));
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
            banner->show_message(tr("Connection settings copied."));
        } catch (const std::exception &) {
            banner->show_message(tr("Could not copy the connection settings."));
        }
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
    auto *provider_status = label({});
    provider_status->setObjectName("ai_provider_status");
    provider_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    provider->addWidget(provider_status);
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
    auto *task = selector(ask, tr("Request type"), "ai_task",
                          {{"question", tr("Only my question")},
                           {"tags", tr("Suggest tags for selected applications")},
                           {"report", tr("Explain the last workspace run")},
                           {"usage", tr("Explain current system usage")},
                           {"task", tr("Propose actions using selected applications")}});
    auto *selection = label({}, "caption");
    selection->setObjectName("ai_selection");
    auto *review = button(tr("Show list"), "quiet");
    review->setObjectName("ai_review_selection");
    review->setCheckable(true);
    auto *summary = new QHBoxLayout;
    summary->addWidget(selection, 1);
    summary->addWidget(review);
    ask->addLayout(summary);
    auto *names = new QPlainTextEdit;
    names->setObjectName("ai_selected_names");
    names->setAccessibleName(tr("Applications to include in this request"));
    names->setReadOnly(true);
    names->setFixedHeight(appearance::scaled(*settings, 96));
    ask->addWidget(names);
    auto *prompt = new QPlainTextEdit;
    prompt->setObjectName("ai_prompt");
    prompt->setPlaceholderText(tr("Describe the task. Do not enter passwords, keys or private messages."));
    prompt->setFixedHeight(appearance::scaled(*settings, 92));
    prompt->setTabChangesFocus(true);
    field(ask, tr("Your request"), prompt);
    auto *send = button(tr("Send request"), "primary");
    send->setObjectName("ai_send");
    auto *destination = label({}, "caption");
    destination->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto *actions = new QHBoxLayout;
    actions->addWidget(send);
    actions->addWidget(destination, 1);
    ask->addLayout(actions);
    auto *output = new QTextEdit;
    output->setObjectName("ai_result");
    output->setReadOnly(true);
    output->setAcceptRichText(false);
    output->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    auto *answer = new AnswerDocument(output);
    output->setMinimumHeight(appearance::scaled(*settings, 110));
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
    show_payload->setObjectName("ai_show_payload");
    show_payload->setCheckable(true);
    log->addWidget(show_payload, 0, Qt::AlignLeft);
    log->addWidget(payload);
    for (auto *editor : {names, prompt, activity, payload})
        editor->setProperty("rounded_surface", true);
    payload->hide();
    const auto refresh_payload = [=] {
        const bool available = cloud->has_payload();
        show_payload->setVisible(available);
        if (!available)
            show_payload->setChecked(false);
        const bool visible =
            master->isChecked() && show_payload->isChecked() && pages->currentIndex() == pages->count() - 1;
        if (!visible) {
            if (!payload->document()->isEmpty())
                payload->clear();
            payload->setProperty("payload_revision", {});
        } else if (payload->property("payload_revision") != QVariant::fromValue(cloud->payload_revision())) {
            payload->setPlainText(cloud->last_payload());
            payload->setProperty("payload_revision", QVariant::fromValue(cloud->payload_revision()));
        }
        payload->setVisible(visible);
    };
    connect(show_payload, &QPushButton::toggled, payload, refresh_payload);
    connect(pages, &QStackedWidget::currentChanged, payload, refresh_payload);
    connect(cloud, &AiCloud::changed, payload, refresh_payload);
    connect(master, &QCheckBox::toggled, payload, refresh_payload);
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
                         {"ai/daily_limit", budget->value()}};
        if (direct->isChecked()) {
            data.insert("ai/provider", name);
            data.insert("ai/model", selected);
            if (!selected.isEmpty())
                data.insert(ai::model_key(name, selected), mode->currentData());
        }
        for (const auto &[id, box] : event_controls)
            data.insert("ai/events/" + id, box->isChecked());
        return data;
    };
    const auto original = std::make_shared<QVariantMap>(values());
    const auto refresh = [=] {
        const auto preferences = values();
        const auto enabled = master->isChecked();
        intro->setVisible(!enabled);
        layout->setStretch(layout->count() - 1, enabled ? 0 : 1);
        tabs->setVisible(enabled);
        pages->setVisible(enabled);
        tabs->setTabVisible(1, external->isChecked());
        for (const int index : {2, 3, 4})
            tabs->setTabVisible(index, direct->isChecked());
        if (!tabs->isTabVisible(tabs->currentIndex()))
            tabs->setCurrentIndex(0);
        const auto dirty = preferences != *original;
        const bool valid_model = ai::valid_model(model->text().trimmed());
        const auto valid = !direct->isChecked() || valid_model;
        const bool available = !service->profile_busy() && !service->restart_required() && !cloud->busy();
        const auto retry = !enabled && settings->property(ai::disable_pending).toBool();
        apply->setText(retry ? tr("Retry") : tr("Apply AI settings"));
        apply->setVisible(retry || (enabled && dirty && !cloud->busy()));
        apply->setEnabled((retry || (dirty && valid)) && available);
        const bool direct_ready =
            !dirty && valid && direct->isChecked() && enabled && available && key->text().isEmpty();
        send->setEnabled(direct_ready);
        test->setEnabled(direct_ready);
        provider_status->setText(cloud->provider_status());
        provider_status->setVisible(!dirty && !cloud->busy() && !cloud->provider_status().isEmpty());
        cancel->setVisible(cloud->busy() && !cloud->store_busy());
        save_key->setEnabled(!key->text().trimmed().isEmpty() && available);
        remove_key->setEnabled(available);
        vendor->setEnabled(!cloud->busy());
        models->setEnabled(!cloud->busy());
        model->setEnabled(!cloud->busy());
        task->setEnabled(!cloud->busy());
        destination->setText(valid_model ? vendor->currentText() + " · " + model->text().trimmed() : QString{});
        if (retry)
            notice->setText(tr("AI is off for this session. Retry saving to keep it off after a restart."));
        else if (cloud->busy()) {
            banner->dismiss();
            notice->setText(cloud->summary());
        } else if (service->restart_required() || service->profile_busy())
            notice->setText(tr("Wait for the profile operation to finish or restart Fora.Deck if required."));
        else if (!direct->isChecked() && !external->isChecked())
            notice->setText(tr("Choose how to connect on the Access tab."));
        else if (!valid)
            notice->setText(tr("Choose a model on the Provider tab."));
        else if (direct->isChecked() && !key->text().isEmpty())
            notice->setText(tr("Save or clear the key on the Provider tab before sending a request."));
        else if (dirty)
            notice->setText(tr("Apply these settings before making a request."));
        else
            notice->clear();
        const auto address = ai_service->endpoint();
        copy->setEnabled(!address.isEmpty() && !dirty);
        notice->setVisible((enabled || retry) && !notice->text().isEmpty());
        if (address != endpoint->property("connection").toString()) {
            endpoint->setProperty("connection", address);
            endpoint->setText(address.isEmpty() ? QString{} : "--mcp --connect " + address);
        }
        pair->setText(ai_service->paired() ? tr("A client is connected.") : tr("No client connected."));
        disconnect->setVisible(ai_service->paired());
        answer->display(cloud->answer(), cloud->answer_markdown());
        activity->setPlaceholderText(tr("No actions yet."));
        const auto history = ai_service->activity().join("\n\n");
        if (activity->toPlainText() != history)
            activity->setPlainText(history);
    };
    const auto show_selection = [=] {
        const auto kind = task->currentData().toString();
        const bool uses_selection = kind == "tags" || kind == "task";
        const auto ids = uses_selection ? cloud->selected_ids() : QVector<qint64>{};
        review->setVisible(!ids.isEmpty());
        if (ids.isEmpty()) {
            const QSignalBlocker blocked(review);
            review->setChecked(false);
        }
        names->setVisible(review->isChecked());
        review->setText(review->isChecked() ? tr("Hide list") : tr("Show list"));
        if (review->isChecked()) {
            QStringList lines;
            lines.reserve(ids.size());
            for (const auto id : ids)
                if (const auto *app = service->model.find(id))
                    lines.append(app->name);
            const auto list = lines.join('\n');
            if (names->toPlainText() != list)
                names->setPlainText(list);
        } else if (!names->document()->isEmpty())
            names->clear();
        if (!uses_selection)
            selection->setText(kind == "report"  ? tr("The report excludes application names, URLs and window titles.")
                               : kind == "usage" ? tr("Only aggregate measurements will be sent.")
                                                 : tr("No catalog or monitoring data will be included."));
        else if (ids.isEmpty())
            selection->setText(kind == "tags" ? tr("Select applications in the library before asking for tags.")
                                              : tr("No applications selected."));
        else {
            const auto *app = service->model.find(ids.first());
            const auto first = app ? app->name.simplified() : QString{};
            const auto preview = ids.size() > 1 || first.size() > 40 ? first.left(40) + "…" : first;
            selection->setText(tr("Applications in this request (%1) — %2").arg(ids.size()).arg(preview));
        }
    };
    connect(task, &QComboBox::currentIndexChanged, page, show_selection);
    connect(review, &QPushButton::toggled, page, show_selection);
    connect(service, &DesktopService::selections_changed, page, show_selection);
    connect(service, &DesktopService::selection_changed, page, [=] {
        if (service->selections().isEmpty())
            show_selection();
    });
    connect(service, &DesktopService::catalog_changed, page, show_selection);
    const auto disable = [=] {
        // Keep the session closed even if the shared settings cache rolls back to an enabled profile.
        settings->setProperty(ai::disable_pending, true);
        original->insert("ai/enabled", false);
        ai_service->reload();
        const auto saved = profile_settings::apply_changes(*settings, {{"ai/enabled", false}});
        settings->setProperty(ai::disable_pending, !saved);
        refresh();
        return saved;
    };
    connect(master, &QCheckBox::toggled, page, [=](bool enabled) {
        banner->dismiss();
        if (!enabled && (settings->value("ai/enabled").toBool() || settings->property(ai::disable_pending).toBool()))
            disable();
        else
            refresh();
        fit(enabled);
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
        if (!master->isChecked()) {
            if (disable())
                banner->show_message(tr("AI settings applied."));
            return;
        }
        const auto data = values();
        if (!profile_settings::apply_changes(*settings, data)) {
            {
                const QSignalBlocker blocked(master);
                master->setChecked(false);
            }
            disable();
            fit(false);
            banner->show_message(tr("Settings could not be saved. AI has been turned off."));
            return;
        }
        settings->setProperty(ai::disable_pending, false);
        *original = data;
        ai_service->reload();
        refresh();
        if (!external->isChecked() || !ai_service->endpoint().isEmpty())
            banner->show_message(tr("AI settings applied."));
    });
    connect(send, &QPushButton::clicked, page,
            [=] { cloud->ask(task->currentData().toString(), prompt->toPlainText()); });
    connect(test, &QPushButton::clicked, page, [=] { cloud->ask("test"); });
    connect(cancel, &QPushButton::clicked, cloud, &AiCloud::cancel);
    for (auto *button : window->findChildren<QPushButton *>())
        button->setAutoDefault(false);
    show_selection();
    refresh_payload();
    refresh();
    fit(master->isChecked());
    if (master->isChecked() && direct->isChecked())
        tabs->setCurrentIndex(4);
    return window;
}
