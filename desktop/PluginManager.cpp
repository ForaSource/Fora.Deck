#include <algorithm>
#include <atomic>
#include <QCheckBox>
#include <QComboBox>
#include <QDeadlineTimer>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPluginLoader>
#include <QPointer>
#include <QPromise>
#include <QPushButton>
#include <QSaveFile>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTimer>
#include <QVBoxLayout>
#include <utility>

#include "../sdk/foradeck/plugin_v1.h"
#include "ApplicationPaths.h"
#include "DesktopService.h"
#include "NativePluginImage.h"
#include "plugin_background.h"
#include "PluginApi.h"
#include "PluginManager.h"
#include "PluginRunner.h"
#include "ProfileBackup.h"
#include "ProfileSettings.h"
#include "UiHelpers.h"

namespace {
const QString external_manifests_key = QStringLiteral("sources/external_manifests");
const QString plugin_theme_key = QStringLiteral("appearance/plugin_theme");
const QString legacy_theme_key = QStringLiteral("appearance/theme");
using foradeck::plugin_kind;
using foradeck::plugin_package;
using foradeck::PluginMarket;
using foradeck::plugin::PluginHost;
using foradeck::plugin::PluginV1;
using ui_helpers::label;

const QStringList collections{"catalog.applications", "catalog.tags", "catalog.savedFilters", "workspaces",
                              "scenarios"};

QString message(const char *text) {
    return QCoreApplication::translate("Fora.Deck", text);
}

QString trust_label(const plugin_kind kind) {
    return kind == plugin_kind::native ? message("C++: no isolation") : message("JavaScript: isolated");
}

QJsonObject error_reply(const QString &code) {
    return {{"error", QJsonObject{{"code", code}}}};
}

QLabel *plain_label(const QString &text, QWidget *parent = nullptr) {
    auto *label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

QLabel *market_badge() {
    auto *badge = plain_label(message("Plugin market"));
    badge->setObjectName("plugin_origin");
    badge->setToolTip(message("The market lists the package. It does not verify the author or grant permissions."));
    return badge;
}

QLabel *plugin_icon(const QString &name, int size, const QImage &image = {}) {
    auto *icon = ui_helpers::icon_badge(name, size, image);
    icon->setObjectName("plugin_icon");
    return icon;
}

QLabel *plugin_icon(const plugin_package &package, int size) {
    return plugin_icon(package.theme_name.isEmpty() ? "plugin" : "palette", size, package.icon);
}

QFrame *divider() {
    auto *line = new QFrame;
    line->setObjectName("inspector_separator");
    line->setFixedHeight(1);
    return line;
}

class PluginListDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override {
        return {0, option.fontMetrics.height() * 2 + 24};
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        const auto bounds = option.rect.adjusted(2, 2, -2, -2);
        const bool selected = option.state.testFlag(QStyle::State_Selected);
        auto palette = option.palette;
        const auto colors = option.widget ? PluginPresentation::widget_palette(*option.widget) : QJsonObject{};
        if (!colors.isEmpty()) {
            const QColor marker(colors.value("selectionMarker").toString());
            palette.setColor(QPalette::Link, marker.isValid() ? marker : palette.highlightedText().color());
        }
        if (selected)
            appearance::paint_selection(*painter, bounds, palette, 8, option.state.testFlag(QStyle::State_HasFocus));
        else if (option.state.testFlag(QStyle::State_MouseOver)) {
            painter->setBrush(palette.alternateBase());
            painter->setPen(Qt::NoPen);
            painter->drawRoundedRect(bounds, 8, 8);
        }
        const int size = option.fontMetrics.height() + 4;
        const auto color = selected ? palette.highlightedText().color() : palette.text().color();
        const auto state = selected ? appearance::icon_state::item_selected : appearance::icon_state::normal;
        auto icon = index.data(Qt::DecorationRole).value<QIcon>();
        if (icon.isNull())
            icon = appearance::icon(index.data(Qt::UserRole + 1).toString(), color, state);
        icon.paint(painter, QRect(bounds.left() + 12, bounds.center().y() - size / 2, size, size));
        auto text = bounds.adjusted(size + 22, 0, -8, 0);
        text.setHeight(bounds.height() / 2);
        auto font = option.font;
        font.setWeight(QFont::DemiBold);
        painter->setFont(font);
        painter->setPen(color);
        painter->drawText(text, Qt::AlignLeft | Qt::AlignBottom,
                          QFontMetrics(font).elidedText(index.data().toString(), Qt::ElideRight, text.width()));
        text.translate(0, text.height() + 2);
        painter->setFont(option.font);
        if (!selected)
            painter->setPen(palette.placeholderText().color());
        painter->drawText(
            text, Qt::AlignLeft | Qt::AlignTop,
            option.fontMetrics.elidedText(index.data(Qt::UserRole + 2).toString(), Qt::ElideRight, text.width()));
        painter->restore();
    }
};

class PluginPage final : public QWidget {
public:
    PluginPage(const QSettings &settings, QWidget *parent)
        : QWidget(parent), comparison_width(appearance::scaled(settings, 580)) {
        setObjectName("plugins_page");
        // Let the viewport width drive reflow even while the header is laid out in one row.
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        const int gap = appearance::scaled(settings, 12);
        content->setSpacing(gap);
        header->setSpacing(gap);
        actions->setSpacing(gap);
        heading->setProperty("heading", true);
        reload->setObjectName("refresh_plugins");
        reload->setToolTip(message("Refresh plugins"));
        reload->setAccessibleName(message("Refresh plugins"));
        authoring->setObjectName("plugin_authoring");
        add->setObjectName("add_plugin_manifest");
        add->setToolTip(message("Add plugin manifest…"));
        add->setAccessibleName(message("Add plugin manifest…"));
        actions->addWidget(reload);
        actions->addWidget(authoring);
        actions->addWidget(add);
        header->addWidget(heading, 1);
        header->addLayout(actions);
        content->addLayout(header);
        tabs->setObjectName("application_options_tabs");
        tabs->setDrawBase(false);
        tabs->setExpanding(false);
        tabs->addTab(message("My plugins"));
        tabs->addTab(message("Plugin market"));
        content->addWidget(tabs);
        content->addWidget(pages, 1);
        pages->addWidget(installed);
        pages->addWidget(store);
        connect(tabs, &QTabBar::currentChanged, pages, &QStackedWidget::setCurrentIndex);
        connect(tabs, &QTabBar::currentChanged, this, [this](int index) { add->setVisible(index == 0); });
        connect(browse, &QPushButton::clicked, this, [this] { tabs->setCurrentIndex(1); });
    }

    QVBoxLayout *const content = new QVBoxLayout(this);
    QPushButton *const reload = ui_helpers::button(message("Refresh"), "quiet", "refresh");
    QPushButton *const authoring = ui_helpers::button(message("Create with AI…"), "quiet", "file");
    QPushButton *const add = ui_helpers::button(message("Add manifest…"), nullptr, "add");
    QPushButton *const browse = ui_helpers::button(message("Browse plugins"), "primary", "grid");
    QTabBar *const tabs = new QTabBar;
    QWidget *const installed = new QWidget;
    QWidget *const store = new QWidget;
    QBoxLayout *const cards = new QHBoxLayout;
    QBoxLayout *const body = new QHBoxLayout;
    QBoxLayout *const filters = new QHBoxLayout;
    bool requested = false;
    QString selection;
    std::function<void()> render_market;
    std::function<void(const QString &)> find_in_market;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event->type() == QEvent::Resize || event->type() == QEvent::FontChange) {
            if (auto *text = qobject_cast<QLabel *>(watched); text && text->width() > 0)
                text->setMinimumHeight(text->heightForWidth(text->width()));
        }
        return QWidget::eventFilter(watched, event);
    }

    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        const auto margins = content->contentsMargins();
        const int available = width() - margins.left() - margins.right();
        const int actions_width = actions->sizeHint().width();
        const int header_width = heading->sizeHint().width() + header->spacing() + actions_width;
        header->setDirection(available >= header_width ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
        const auto direction = available >= comparison_width ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom;
        cards->setDirection(direction);
        body->setDirection(direction);
        filters->setDirection(direction);
    }

private:
    QLabel *const heading = plain_label(message("Plugins"), this);
    QBoxLayout *const header = new QHBoxLayout;
    ui_helpers::AdaptiveToolbar *const actions = new ui_helpers::AdaptiveToolbar;
    QStackedWidget *const pages = new QStackedWidget;
    const int comparison_width;
};

void show_authoring_tools(DesktopService &service, QWidget *parent) {
    auto *dialog = new QDialog(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("plugin_authoring_dialog");
    dialog->setWindowTitle(message("Create a plugin with AI"));
    const int gap = appearance::scaled(service.settings, 12);
    const int margin = appearance::scaled(service.settings, 20);
    auto *layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(margin, margin, margin, margin);
    layout->setSpacing(gap);
    auto *body = new QWidget;
    auto *sections = new QVBoxLayout(body);
    sections->setContentsMargins(0, 0, 0, 0);
    sections->setSpacing(gap);
    sections->addWidget(label(message("Plugin authoring guide"), "application_title"));
    sections->addWidget(label(message("Attach the guide to a chat and describe your idea. It includes the API, "
                                      "examples and installation steps."),
                              "muted"));
    auto *save = ui_helpers::button(message("Save guide…"), "primary", "download");
    save->setObjectName("save_plugin_guide");
    sections->addWidget(save, 0, Qt::AlignLeft);
    QObject::connect(save, &QPushButton::clicked, dialog, [dialog, &service] {
        auto *picker = new QFileDialog(dialog, message("Save plugin authoring guide"), "AI-PLUGIN-GENERATION-MANUAL.md",
                                       message("Markdown files (*.md)"));
        picker->setAttribute(Qt::WA_DeleteOnClose);
        picker->setAcceptMode(QFileDialog::AcceptSave);
        picker->setDefaultSuffix("md");
        QObject::connect(picker, &QFileDialog::fileSelected, dialog, [dialog, &service](const QString &path) {
            if (service.library_path().isEmpty()) {
                service.notify(message("Could not save the plugin guide."));
                return;
            }
            try {
                ProfileBackup::validate_output_path(path, service.library_path(), service.settings.fileName());
            } catch (const std::exception &error) {
                service.notify(QString::fromUtf8(error.what()));
                return;
            }
            QFile guide(":/authoring/docs/plugin-authoring.md");
            const auto bytes = guide.open(QIODevice::ReadOnly) ? guide.readAll() : QByteArray{};
            QSaveFile file(path);
            const auto saved = !bytes.isEmpty() && file.open(QIODevice::WriteOnly) &&
                               file.write(bytes) == bytes.size() && file.commit();
            dialog->accept();
            service.notify(saved ? message("Plugin guide saved.") : message("Could not save the plugin guide."));
        });
        picker->open();
    });

    ui_helpers::settings_section(sections, message("Local MCP server"));
    sections->addWidget(label(message("If your client supports MCP, add this configuration to check plugin designs "
                                      "without opening your library."),
                              "muted"));
    auto *actions = new QHBoxLayout;
    try {
        auto *config = new QPlainTextEdit(PluginManager::mcp_configuration());
        config->setObjectName("plugin_mcp_config");
        config->setAccessibleName(message("MCP configuration"));
        config->setReadOnly(true);
        config->setTabChangesFocus(true);
        config->setMinimumHeight(config->fontMetrics().lineSpacing() * 6 + 2 * gap);
        sections->addWidget(config, 1);
        auto *privacy = new QHBoxLayout;
        privacy->setSpacing(gap / 2);
        privacy->addWidget(plugin_icon("lock", 2 * gap));
        privacy->addWidget(label(message("Keep this configuration private. It contains a local path."), "caption"), 1);
        sections->addLayout(privacy);
        auto *copy = ui_helpers::button(message("Copy configuration"), nullptr, "copy");
        copy->setObjectName("copy_plugin_config");
        actions->addWidget(copy);
        QObject::connect(copy, &QPushButton::clicked, dialog, [config] {
            config->selectAll();
            config->copy();
            config->setFocus();
        });
    } catch (const std::exception &) {
        sections->addWidget(label(message("The application path is unavailable. Restart Fora.Deck to try again.")));
    }
    auto *area = ui_helpers::scroll(body);
    area->setObjectName("plugin_authoring_content");
    layout->addWidget(area, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    actions->addStretch();
    actions->addWidget(buttons);
    layout->addLayout(actions);
    const auto available = dialog->screen()->availableGeometry().size() - QSize(32, 64);
    dialog->resize(QSize(appearance::scaled(service.settings, 640), appearance::scaled(service.settings, 590))
                       .boundedTo(available));
    dialog->open();
}

QScrollArea *plugin_type_comparison(const QSettings &settings, PluginPage *page) {
    auto *area = new QScrollArea(page);
    area->setObjectName("plugin_type_comparison");
    area->setWidgetResizable(true);
    area->setAlignment(Qt::AlignHCenter);
    auto *content = new QWidget;
    // Measure wrapped labels at the same width that the scroll area gives the cards.
    content->setMaximumWidth(appearance::scaled(settings, 820));
    const int gap = appearance::scaled(settings, 16);
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, gap, 0, gap);
    layout->setSpacing(gap);
    layout->addStretch(2);
    layout->addWidget(plugin_icon("plugin", 4 * gap), 0, Qt::AlignHCenter);
    auto *title = label(message("No plugins yet"), "heading");
    title->setAlignment(Qt::AlignCenter);
    layout->addWidget(title);
    auto *hint = label(message("Choose a plugin from the market or add a local manifest."), "muted");
    hint->setAlignment(Qt::AlignCenter);
    layout->addWidget(hint);
    page->browse->setObjectName("browse_plugins");
    layout->addWidget(page->browse, 0, Qt::AlignHCenter);
    layout->addSpacing(gap);
    const auto add_type = [&](const QString &name, const QString &icon, const QString &text) {
        auto *card = new QFrame;
        card->setProperty("card", true);
        auto *row = new QHBoxLayout(card);
        row->setContentsMargins(gap, gap, gap, gap);
        row->setSpacing(gap);
        row->addWidget(plugin_icon(icon, 2 * gap), 0, Qt::AlignTop);
        auto *info = new QVBoxLayout;
        info->addWidget(label(name, "subheading"));
        info->addWidget(label(text, "muted"));
        info->addStretch();
        row->addLayout(info, 1);
        page->cards->addWidget(card);
    };
    add_type("JavaScript", "lock",
             message("Themes and extensions run in isolation. You choose which data they can access."));
    add_type("C++", "settings",
             message("Native integrations have full system access. They need a compatible build and a restart."));
    page->cards->setSpacing(gap);
    layout->addLayout(page->cards);
    layout->addStretch(3);
    for (auto *text : content->findChildren<QLabel *>())
        if (text->wordWrap())
            text->installEventFilter(page);
    area->setWidget(content);
    return area;
}

void setup_market(PluginPage *page, PluginMarket &market, QListWidget *list, const QString &language,
                  const QSettings &settings) {
    const int gap = appearance::scaled(settings, 12);
    auto *layout = new QVBoxLayout(page->store);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(gap);
    auto *search = new QLineEdit;
    search->setObjectName("plugin_search");
    search->setPlaceholderText(message("Search by name or author"));
    search->setAccessibleName(search->placeholderText());
    search->setClearButtonEnabled(true);
    auto *search_icon = search->addAction(appearance::icon("search"), QLineEdit::LeadingPosition);
    search_icon->setProperty("appearance_icon", "search");
    auto *kind = new QComboBox;
    kind->setAccessibleName(message("Plugin type"));
    kind->addItems({message("All types"), "JavaScript", "C++"});
    page->filters->addWidget(search, 1);
    page->filters->addWidget(kind);
    layout->addLayout(page->filters);
    auto *status = label({}, "muted");
    status->setObjectName("market_status");
    layout->addWidget(status);
    auto *area = new QScrollArea;
    area->setObjectName("plugin_market");
    area->setWidgetResizable(true);
    layout->addWidget(area, 1);
    page->find_in_market = [=](const QString &id) {
        kind->setCurrentIndex(0);
        search->setText(id);
        page->tabs->setCurrentIndex(1);
    };
    page->render_market = [=, &market] {
        page->reload->setEnabled(page->tabs->currentIndex() == 0 || !market.busy());
        if (page->tabs->currentIndex() != 1)
            return;
        const bool loading = market.busy() && market.active_id().isEmpty();
        if (auto *old = area->takeWidget())
            old->deleteLater();
        auto *items = new QWidget;
        auto *rows = new QVBoxLayout(items);
        rows->setContentsMargins(0, 0, 0, gap);
        rows->setSpacing(gap);
        const auto query = search->text().trimmed();
        int count = 0;
        for (const auto &plugin : market.plugins()) {
            const auto &package = plugin.package;
            const auto name = package.display_name(language);
            const bool js = package.kind == plugin_kind::javascript;
            if ((kind->currentIndex() != 0 && kind->currentIndex() != (js ? 1 : 2)) ||
                !(name + " " + package.name + " " + package.id + " " + plugin.author)
                     .contains(query, Qt::CaseInsensitive))
                continue;
            ++count;
            auto *card = new QFrame;
            card->setProperty("card", true);
            auto *body = new QVBoxLayout(card);
            body->setSpacing(gap);
            body->setContentsMargins(gap * 2, gap + 4, gap * 2, gap + 4);
            auto *header = new QHBoxLayout;
            header->setSpacing(gap);
            header->addWidget(plugin_icon(package, gap * 4));
            auto *info = new QVBoxLayout;
            info->setSpacing(4);
            info->addWidget(label(name, "application_title"));
            QStringList metadata;
            if (!plugin.author.isEmpty())
                metadata << message("Listed author: %1").arg(plugin.author);
            metadata << trust_label(package.kind) << message("Version %1").arg(package.version);
            info->addWidget(label(metadata.join("   ·   "), "muted"));
            header->addLayout(info, 1);
            header->addWidget(market_badge(), 0, Qt::AlignVCenter);
            body->addLayout(header);
            const auto description =
                language == "ru" && !plugin.description_ru.isEmpty()
                    ? plugin.description_ru
                    : QCoreApplication::translate("MarketDescriptions", plugin.description.toUtf8().constData());
            if (!description.isEmpty())
                body->addWidget(plain_label(description));
            if (plugin.source_only())
                body->addWidget(label(message("Source only. A compatible C++ build is required."), "muted"));
            auto *actions = new QHBoxLayout;
            auto *github = ui_helpers::button("GitHub", "quiet", "external");
            QObject::connect(github, &QPushButton::clicked, page,
                             [url = plugin.github_url()] { QDesktopServices::openUrl(url); });
            actions->addWidget(github);
            actions->addStretch();
            int row = 0;
            while (row < list->count() && list->item(row)->data(Qt::UserRole + 3).toString() != package.id)
                ++row;
            const bool restore = row < list->count() && list->item(row)->data(Qt::UserRole + 4).toBool();
            if (row < list->count() && !restore) {
                auto *open = ui_helpers::button(message("View installed"), nullptr, "chevron_right");
                QObject::connect(open, &QPushButton::clicked, page, [page, list, row] {
                    page->tabs->setCurrentIndex(0);
                    list->setCurrentRow(row);
                });
                actions->addWidget(open);
            } else if (!plugin.source_only()) {
                auto *install = ui_helpers::button(market.active_id() == package.id ? message("Installing…")
                                                   : restore                        ? message("Restore")
                                                                                    : message("Install"),
                                                   "primary", "download");
                install->setObjectName("install_plugin");
                install->setEnabled(!plugin.read_only && !market.busy() && page->add->isEnabled());
                QObject::connect(install, &QPushButton::clicked, page,
                                 [&market, id = package.id] { market.download(id); });
                actions->addWidget(install);
            }
            body->addLayout(actions);
            rows->addWidget(card);
        }
        rows->addStretch();
        area->setWidget(items);
        status->setText(loading                      ? message("Loading plugins from GitHub…")
                        : !market.error().isEmpty()  ? market.error()
                        : market.plugins().isEmpty() ? message("No plugins are available yet.")
                        : count == 0                 ? message("No matching plugins.")
                                     : QStringLiteral("ForaSource / Fora.Deck.Plugins  ·  %1").arg(count));
    };
    QObject::connect(search, &QLineEdit::textChanged, page, page->render_market);
    QObject::connect(kind, &QComboBox::currentIndexChanged, page, page->render_market);
    QObject::connect(&market, &PluginMarket::changed, page, page->render_market);
    QObject::connect(page->tabs, &QTabBar::currentChanged, page, [page, &market](int index) {
        if (index == 1 && !page->requested) {
            page->requested = true;
            if (market.plugins().isEmpty() && !market.busy()) {
                market.refresh();
                return;
            }
        }
        page->render_market();
    });
}

QString approval_path(const DesktopService &service) {
    return QFileInfo(service.settings.fileName()).dir().filePath("plugin-authorizations.ini");
}
}

// QSettings remembers the first error for the object's lifetime. Use a fresh writer
// for each attempt; same-process readers share the INI cache even when sync fails.
bool PluginManager::save_approvals(const QVariantMap &changes) {
    // Syncing a directory in place of the INI can discard unrelated approvals from the shared cache.
    const QFileInfo file(approvals.fileName());
    if (file.exists() && !file.isFile())
        return false;
    QVariantMap previous;
    for (auto it = changes.cbegin(); it != changes.cend(); ++it)
        previous.insert(it.key(), approvals.value(it.key()));
    QSettings writer(approvals.fileName(), QSettings::IniFormat);
    writer.setFallbacksEnabled(false);
    const auto apply = [&](const QVariantMap &values) {
        for (auto it = values.cbegin(); it != values.cend(); ++it) {
            if (it.value().isValid())
                writer.setValue(it.key(), it.value());
            else
                writer.remove(it.key());
        }
    };
    apply(changes);
    if (!allow_approval_write || allow_approval_write()) {
        writer.sync();
        if (writer.status() == QSettings::NoError)
            return true;
    }
    apply(previous);
    return false;
}

QVariantMap PluginManager::revoked_approvals(const plugin_package &package) const {
    QVariantMap changes;
    for (const auto *key : {"enabled", "digest", "grants"})
        changes.insert(setting_key(package, key), QVariant{});
    return changes;
}

namespace {
QString collection_name(const QString &name) {
    if (name == "catalog.applications")
        return message("Applications");
    if (name == "catalog.tags")
        return message("Tags");
    if (name == "catalog.savedFilters")
        return message("Saved filters");
    if (name == "workspaces")
        return message("Workspaces");
    return message("Scenarios");
}

const QList<QPair<QString, const char *>> capabilities{
    {"read", QT_TRANSLATE_NOOP("Fora.Deck", "Read basic data")},
    {"readSensitive", QT_TRANSLATE_NOOP("Fora.Deck", "Read sensitive record details")},
    {"edit", QT_TRANSLATE_NOOP("Fora.Deck", "Propose additions and edits")},
    {"changeTargets", QT_TRANSLATE_NOOP("Fora.Deck", "Propose changing launch targets")},
    {"remove", QT_TRANSLATE_NOOP("Fora.Deck", "Propose removals")}};

bool supports_capability(const QString &collection, const QString &capability) {
    if (collection == "catalog.tags" && capability == "readSensitive")
        return false;
    return capability != "changeTargets" || (collection != "catalog.tags" && collection != "catalog.savedFilters");
}

class NativeHost final : public PluginHost {
public:
    using Dispatch =
        std::function<void(const QString &, const QJsonObject &, std::function<void(const QJsonObject &)>)>;
    explicit NativeHost(Dispatch dispatch) : dispatch(std::move(dispatch)) {}

    void deliver(const QString &event, const QJsonObject &data) {
        const auto snapshot = *handlers;
        for (auto it = snapshot.cbegin(); it != snapshot.cend(); ++it)
            if (it->first == event && handlers->contains(it.key()))
                it->second(data);
    }

    void disconnect() { handlers->clear(); }

protected:
    Reply request(const QString &method, const QJsonObject &parameters) override {
        auto promise = std::make_shared<QPromise<QJsonObject>>();
        promise->start();
        auto future = promise->future();
        dispatch(method, parameters, [promise](const QJsonObject &reply) {
            promise->addResult(reply);
            promise->finish();
        });
        return future;
    }

    Unsubscribe subscribe(const QString &event, Handler handler) override {
        const auto id = ++next_handler;
        handlers->insert(id, {event, std::move(handler)});
        return [weak = std::weak_ptr(handlers), id] {
            if (auto active = weak.lock())
                active->remove(id);
        };
    }

private:
    Dispatch dispatch;
    std::shared_ptr<QHash<quint64, QPair<QString, Handler>>> handlers =
        std::make_shared<QHash<quint64, QPair<QString, Handler>>>();
    quint64 next_handler = 0;
};
}

struct PluginManager::Session {
    std::shared_ptr<std::atomic_bool> active = std::make_shared<std::atomic_bool>(true);
    plugin_package package;
    QSet<QString> grants;
    QDeadlineTimer interaction;
    QSet<QString> pending;
    std::unique_ptr<PluginRunner> runner;
    std::unique_ptr<QPluginLoader> native_loader;
    std::unique_ptr<NativeHost> native_host;
    PluginV1 *native = nullptr;
    bool ready = false;
    int native_dispatch_depth = 0;
    bool native_stop_pending = false;
};

QString PluginManager::mcp_configuration(const QString &connection) {
    const auto image = application_paths::appimage_file();
    const auto executable = image.isEmpty() ? QCoreApplication::applicationFilePath() : image;
    QJsonArray args{"--mcp"};
    if (!connection.isEmpty()) {
        args.append("--connect");
        args.append(connection);
    }
    const QJsonObject entry{{"command", QDir::toNativeSeparators(executable)}, {"args", args}};
    const QJsonObject configuration{{"mcpServers", QJsonObject{{"foradeck", entry}}}};
    return QString::fromUtf8(QJsonDocument(configuration).toJson()).trimmed();
}

PluginManager::PluginManager(DesktopService &service, QWidget &window, const bool startup_theme)
    : QObject(&window), service(service), window(window), approvals(approval_path(service), QSettings::IniFormat),
      profile_directory(QFileInfo(service.settings.fileName()).absolutePath()),
      interface_language(Localization::language(service.settings.value("interface/language", "system").toString())),
      presentation(&service), catalog(service, &window, this) {
    presentation.set_main_window(&window);
    approvals.setFallbacksEnabled(false);
    if (service.settings.value(profile_settings::plugin_cleanup_pending).toBool())
        clear_profile_approvals();
    native_plugin_image::retry_pending(approvals);
    connect(&market, &PluginMarket::downloaded, this,
            [this](const auto &plugin, const QByteArray &entry, const QByteArray &license) {
                const auto check = std::exchange(market_approval, {});
                if (!check || check())
                    install(plugin, entry, license);
            });
    connect(&service, &DesktopService::catalog_changed, this, &PluginManager::synchronize, Qt::QueuedConnection);
    connect(&service, &DesktopService::profile_state_changed, this, &PluginManager::synchronize, Qt::QueuedConnection);
    connect(&service, &DesktopService::profile_state_changed, this, [this] {
        if (this->service.restart_required() && !profile_invalidated) {
            profile_invalidated = true;
            while (!sessions.empty())
                stop(sessions.begin()->first);
            clear_profile_approvals();
            emit status_changed();
        }
    });
    connect(&service, &DesktopService::operation_changed, this, [this](const operation_result &operation) {
        if (operation.operation != "profile_restore")
            return;
        if (operation.state == operation_state::loading) {
            profile_suspended = true;
            QStringList scripts;
            for (const auto &[id, session] : sessions)
                if (session->runner)
                    scripts.append(id);
            for (const auto &id : scripts)
                stop(id);
        } else {
            profile_suspended = false;
            synchronize();
        }
        emit status_changed();
    });
    connect(&catalog, &PluginCatalog::collection_changed, this,
            [this](const QString &collection, const bool sensitive_only) {
                if (profile_suspended || profile_invalidated)
                    return;
                QStringList ids;
                for (const auto &[id, session] : sessions)
                    if (session->grants.contains(collection + ".read") &&
                        (!sensitive_only || session->grants.contains(collection + ".readSensitive")))
                        ids.append(id);
                for (const auto &id : ids) {
                    if (const auto current = sessions.find(id); current != sessions.end())
                        send_event(current->second, collection + ".changed", {});
                }
            });
    connect(&presentation, &PluginPresentation::changed, this, &PluginManager::status_changed);
    connect(&presentation, &PluginPresentation::changed, this, &PluginManager::update_presentation,
            Qt::QueuedConnection);
    connect(&service, &DesktopService::appearance_changed, this, [this] {
        if (this->service.settings.contains(plugin_theme_key) && approvals.contains(legacy_theme_key) &&
            !save_approvals({{legacy_theme_key, QVariant{}}}))
            this->service.notify(message("Could not save plugin settings."));
        update_presentation();
    });
    connect(&presentation, &PluginPresentation::interaction, this, [this](const QString &id, const QJsonObject &data) {
        if (const auto session = sessions.find(id); session != sessions.end()) {
            // Only an explicit button press can authorize one proposal, never a setting change.
            session->second->interaction = data.value("type") == "click" ? QDeadlineTimer(5000) : QDeadlineTimer();
            send_event(session->second, data.contains("page") ? "ui.pages.interaction" : "ui.panels.interaction", data);
        }
    });
    prioritize_startup_theme = startup_theme && !application_paths::startup_check();
    update_presentation();
    refresh();
    // A selected sandboxed theme without data grants can publish before the catalog opens.
    if (prioritize_startup_theme && waiting_for_startup_theme() && !service.profile_busy()) {
        const auto package = std::ranges::find(packages, selected_theme(), &plugin_package::id);
        if (package->kind == plugin_kind::javascript && !sessions.contains(package->id) && grants(*package).isEmpty())
            start(*package);
    }
}

PluginManager::~PluginManager() {
    while (!sessions.empty())
        stop(sessions.begin()->first);
}

QString PluginManager::setting_key(const plugin_package &package, const QString &key) const {
    return "packages/" + package.id + "/" + key;
}

void PluginManager::clear_profile_approvals() {
    // The marker is committed with the new profile. Never resume plugins before
    // the separate authorization file has also been updated successfully.
    const QFileInfo file(approvals.fileName());
    approvals.sync();
    const auto keys = approvals.allKeys();
    const auto images = native_plugin_image::cleanup_key(approvals);
    if (approvals.status() == QSettings::NoError && (!file.exists() || (file.isFile() && file.isReadable()))) {
        for (const auto &key : keys) {
            const bool market_record = key.startsWith("packages/") && key.count('/') == 2 &&
                                       (key.endsWith("/market_digest") || key.endsWith("/market_author"));
            if (key != external_manifests_key && !market_record && key != images)
                approvals.remove(key);
        }
        approvals.sync();
        if (approvals.status() == QSettings::NoError) {
            service.settings.remove(profile_settings::plugin_cleanup_pending);
            service.settings.sync();
            if (service.settings.status() == QSettings::NoError)
                return;
            service.settings.setValue(profile_settings::plugin_cleanup_pending, true);
        }
    }
    profile_invalidated = true;
    QTimer::singleShot(0, this, [this] {
        service.notify(message(
            "Could not clear plugin permissions. Plugins are disabled. Check profile access and restart Fora.Deck."));
    });
}

bool PluginManager::approved(const plugin_package &package) const {
    return !profile_invalidated && !package.digest.isEmpty() && package.error.isEmpty() &&
           approvals.value(setting_key(package, "digest")).toByteArray() == package.digest.toHex();
}

bool PluginManager::has_selected_theme() const {
    const auto id = selected_theme();
    if (id.isEmpty() || service.safe_mode())
        return false;
    const auto package = std::ranges::find(packages, id, &plugin_package::id);
    return package != packages.end() && approved(*package) && !errors.contains(id) &&
           approvals.value(setting_key(*package, "enabled")).toBool();
}

bool PluginManager::waiting_for_startup_theme() const {
    // Native themes also need a chance to publish, but start only once the catalog is ready.
    return has_selected_theme() && (service.is_ready() || service.is_opening());
}

bool PluginManager::startup_theme_ready() const {
    return has_selected_theme() && presentation.themes().contains(selected_theme());
}

void PluginManager::finish_startup_theme() {
    // The deadline limits the first frame wait. A late theme can still update the visible window.
    prioritize_startup_theme = false;
    QMetaObject::invokeMethod(this, &PluginManager::synchronize, Qt::QueuedConnection);
}

QString PluginManager::selected_theme() const {
    return service.settings.value(plugin_theme_key, approvals.value(legacy_theme_key)).toString();
}

QList<QPair<QString, QString>> PluginManager::available_themes() const {
    QList<QPair<QString, QString>> themes;
    for (const auto &id : presentation.themes()) {
        const auto session = sessions.find(id);
        if (session != sessions.end())
            themes.append({id, session->second->package.theme_display_name(interface_language)});
    }
    return themes;
}

QSet<QString> PluginManager::grants(const plugin_package &package) const {
    if (!approved(package))
        return {};
    const auto values = approvals.value(setting_key(package, "grants")).toStringList();
    return {values.cbegin(), values.cend()};
}

void PluginManager::refresh() {
    packages =
        foradeck::scan_plugin_packages(profile_directory, approvals.value(external_manifests_key).toStringList());
    QStringList stale;
    for (const auto &[id, session] : sessions) {
        const auto current = std::ranges::find_if(packages, [&](const auto &entry) {
            return entry.id == id && entry.error.isEmpty() && entry.digest == session->package.digest &&
                   entry.manifest_path == session->package.manifest_path;
        });
        if (current == packages.end() && session->runner)
            stale.append(id);
    }
    for (const auto &id : stale)
        stop(id);
    synchronize();
    emit status_changed();
}

bool PluginManager::can_install() const {
    return !profile_invalidated && !profile_suspended && !service.profile_busy();
}

void PluginManager::install(const foradeck::market_plugin &plugin, const QByteArray &entry, const QByteArray &license) {
    if (!can_install() || sessions.contains(plugin.package.id)) {
        service.notify(message("The profile is busy. Try installing the plugin again later."));
        return;
    }
    const auto current = std::ranges::find(packages, plugin.package.id, &plugin_package::id);
    if (current != packages.end() && can_restore(*current)) {
        const auto package = *current;
        if (!ui_helpers::confirm(&window, message("Restore plugin"),
                                 message("Restore the missing main.js for %1? Only the original version can be "
                                         "restored. The plugin will be disabled and its permissions reset.")
                                     .arg(package.display_name(interface_language)),
                                 message("Restore")))
            return;
        if (!can_install() || !can_restore(package) || !restore_entry(package, plugin, entry, license)) {
            service.notify(message("Could not restore the plugin. Check that the original version is available and the "
                                   "other files are unchanged."));
            return;
        }
        errors.remove(package.id);
        refresh();
        emit installed(package.manifest_path);
        service.notify(message("Plugin restored. Enable it when you are ready."));
        return;
    }
    const auto package = foradeck::install_market_plugin(plugin, entry, license, profile_directory,
                                                         approvals.value(external_manifests_key).toStringList());
    if (!package.error.isEmpty()) {
        service.notify(package.error);
        return;
    }
    // Installation never inherits grants from a previously removed copy, even with identical bytes.
    auto changes = revoked_approvals(package);
    changes.insert(setting_key(package, "market_digest"), package.digest.toHex());
    changes.insert(setting_key(package, "market_author"), plugin.author);
    if (!save_approvals(changes)) {
        foradeck::remove_market_plugin(package, profile_directory);
        service.notify(message("Could not save plugin settings."));
        return;
    }
    errors.remove(package.id);
    refresh();
    emit installed(package.manifest_path);
    service.notify(
        message("%1 installed. Enable it when you are ready.").arg(package.display_name(interface_language)));
}

bool PluginManager::can_restore(const plugin_package &package) const {
    if (package.error.isEmpty() || !package.digest.isEmpty() || package.kind != plugin_kind::javascript ||
        !foradeck::valid_plugin_id(package.id) || sessions.contains(package.id) ||
        approvals.value(setting_key(package, "market_digest")).toByteArray().size() != 64 ||
        approvals.value(external_manifests_key).toStringList().contains(package.manifest_path) ||
        std::ranges::count(packages, package.id, &plugin_package::id) != 1)
        return false;
    const auto root = QFileInfo(profile_directory).canonicalFilePath();
    const QDir folder(QDir(root).filePath("addons/" + package.id));
    if (root.isEmpty() || folder.canonicalPath() != folder.absolutePath() ||
        folder.filePath("manifest.json") != package.manifest_path)
        return false;
    const auto files = folder.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    const QStringList expected{"manifest.json", "README.md", "LICENSE"};
    return files.size() == expected.size() && std::ranges::all_of(files, [&](const QFileInfo &file) {
               return file.isFile() && !file.isSymLink() && expected.contains(file.fileName()) &&
                      file.canonicalFilePath() == file.absoluteFilePath();
           });
}

bool PluginManager::restore_entry(const plugin_package &package, const foradeck::market_plugin &plugin,
                                  const QByteArray &entry, const QByteArray &license) {
    // Use the regular installer outside addons. Neither a newer build nor a changed manifest may restore code.
    QTemporaryDir stage(QDir(profile_directory).filePath(".plugin-XXXXXX"));
    if (!stage.isValid())
        return false;
    const auto verified = foradeck::install_market_plugin(plugin, entry, license, stage.path(), {});
    if (!verified.error.isEmpty() || verified.kind != plugin_kind::javascript || verified.id != package.id ||
        verified.digest.toHex() != approvals.value(setting_key(package, "market_digest")).toByteArray())
        return false;
    const auto folder = QFileInfo(package.manifest_path).dir();
    const auto unchanged = [&](const QString &name, const QByteArray &bytes) {
        QFile file(folder.filePath(name));
        return file.open(QIODevice::ReadOnly) && file.read(bytes.size() + 1) == bytes && file.error() == QFile::NoError;
    };
    if (!unchanged("manifest.json", plugin.manifest) || !unchanged("README.md", plugin.readme) ||
        !unchanged("LICENSE", license))
        return false;
    // Clear grants before the entry becomes discoverable. Rename never overwrites an existing file.
    return save_approvals(revoked_approvals(package)) && can_restore(package) &&
           QFile::rename(QFileInfo(verified.manifest_path).dir().filePath("main.js"), folder.filePath("main.js"));
}

PluginManager::change_result PluginManager::uninstall(const plugin_package &package,
                                                      const std::function<bool()> &current) {
    const auto copy = plugin_background::copy_path(profile_directory, package.id);
    const bool has_image = !copy.isEmpty() && QFileInfo::exists(copy);
    const auto prompt = has_image ? message("Remove %1, its files and its saved background copy from this profile?")
                                  : message("Remove %1 and its files from this profile?");
    if (!can_install() ||
        !ui_helpers::confirm(&window, message("Uninstall plugin"), prompt.arg(package.display_name(interface_language)),
                             message("Uninstall")) ||
        !can_install() || (current && !current()))
        return {};
    if (package.digest.isEmpty() ||
        approvals.value(setting_key(package, "market_digest")).toByteArray() != package.digest.toHex()) {
        service.notify(message("Could not uninstall the plugin. Check its files and refresh."));
        return {.running = sessions.contains(package.id), .failed = true};
    }
    // Keep ownership metadata until the directory is gone, so a failed removal can be retried.
    if (package.kind == plugin_kind::javascript)
        stop(package.id);
    if (!save_approvals(revoked_approvals(package))) {
        const auto failure = message("Could not save plugin settings. Check the settings again after restarting.");
        errors.insert(package.id, failure);
        service.notify(failure);
        emit status_changed();
        return {.running = sessions.contains(package.id), .failed = true};
    }
    if (!foradeck::remove_market_plugin(package, profile_directory)) {
        service.notify(message("Could not uninstall the plugin. Check its files and refresh."));
        emit status_changed();
        return {.saved = true, .running = sessions.contains(package.id), .failed = true};
    }
    const bool removed_copy = !has_image || (copy == plugin_background::copy_path(profile_directory, package.id) &&
                                             plugin_background::remove_copy(copy));
    if (!removed_copy)
        service.notify(message("Could not remove the background copy."));
    const bool saved = save_approvals(
        {{setting_key(package, "market_digest"), QVariant{}}, {setting_key(package, "market_author"), QVariant{}}});
    if (!saved)
        service.notify(message("Could not save plugin settings."));
    errors.remove(package.id);
    if (service.settings.value(plugin_theme_key).toString() == package.id)
        service.settings.remove(plugin_theme_key);
    refresh();
    if (sessions.contains(package.id))
        service.notify(message("Restart to apply the change."));
    return {
        .saved = saved, .running = sessions.contains(package.id), .removed = true, .failed = !saved || !removed_copy};
}

void PluginManager::add_external_manifest(const QString &path) {
    if (path.isEmpty() || profile_invalidated || profile_suspended || service.profile_busy())
        return;
    const QFileInfo file(path);
    const auto directory = QFileInfo(file.absolutePath()).canonicalFilePath();
    const auto manifest =
        foradeck::read_plugin_package(directory.isEmpty() ? path : QDir(directory).filePath(file.fileName()));
    if (!manifest.error.isEmpty()) {
        service.notify(manifest.error);
        return;
    }

    auto paths = approvals.value(external_manifests_key).toStringList();
    const auto current = foradeck::scan_plugin_packages(profile_directory, paths);
    if (std::ranges::find(current, manifest.manifest_path, &plugin_package::manifest_path) != current.end())
        return;
    if (std::ranges::find(current, manifest.id, &plugin_package::id) != current.end()) {
        service.notify(message("Duplicate plugin identifier."));
        return;
    }
    paths.append(manifest.manifest_path);
    save_external_manifests(paths);
}

bool PluginManager::save_external_manifests(const QStringList &paths) {
    if (!can_install() || !save_approvals({{external_manifests_key, paths}})) {
        service.notify(message("Could not save plugin settings."));
        return false;
    }
    refresh();
    return true;
}

void PluginManager::synchronize() {
    if (!service.is_ready() || service.profile_busy() || profile_invalidated || profile_suspended ||
        service.safe_mode())
        return;
    const bool waiting_for_theme = prioritize_startup_theme && waiting_for_startup_theme();
    for (const auto &package : std::as_const(packages)) {
        if (waiting_for_theme && package.id != selected_theme())
            continue;
        if (approved(package) && approvals.value(setting_key(package, "enabled")).toBool() &&
            !errors.contains(package.id) && !sessions.contains(package.id) && !attempted_native.contains(package.id))
            start(package);
    }
}

void PluginManager::start(const plugin_package &package) {
    const auto entry = foradeck::verified_plugin_entry(package);
    if (entry.isNull()) {
        errors.insert(package.id, message("Plugin files changed. Review the package before enabling it."));
        emit status_changed();
        return;
    }
    auto session = std::make_shared<Session>();
    session->package = package;
    session->grants = grants(package);
    auto *current = session.get();
    const auto id = package.id;
    const auto active = current->active;

    if (package.kind == plugin_kind::javascript) {
        current->runner = std::make_unique<PluginRunner>();
        connect(current->runner.get(), &PluginRunner::ready, this, [this, current, active] {
            if (*active) {
                current->ready = true;
                emit status_changed();
            }
        });
        connect(current->runner.get(), &PluginRunner::failed, this, [this, id, active](const QString &reason) {
            if (!*active)
                return;
            errors.insert(id, reason);
            QTimer::singleShot(0, this, [this, id, active] {
                if (*active)
                    stop(id);
            });
        });
        connect(current->runner.get(), &PluginRunner::message, this,
                [this, id, current, active](const QJsonObject &frame) {
                    const auto request_id = frame.value("id").toString();
                    const auto method = frame.value("method").toString();
                    if (!*active || request_id.isEmpty() || request_id.size() > 64 || method.isEmpty() ||
                        method.size() > 128 || !frame.value("params").isObject() || current->pending.size() >= 32 ||
                        current->pending.contains(request_id)) {
                        if (*active)
                            QTimer::singleShot(0, this, [this, id, active] {
                                if (*active) {
                                    errors.insert(id, message("Invalid plugin request."));
                                    stop(id);
                                }
                            });
                        return;
                    }
                    current->pending.insert(request_id);
                    request(id, method, frame.value("params").toObject(),
                            [current, active, request_id](const QJsonObject &reply) {
                                if (!*active)
                                    return;
                                current->pending.remove(request_id);
                                auto payload = reply;
                                payload.insert("id", request_id);
                                current->runner->send(payload);
                            });
                });
        sessions.emplace(id, session);
        if (!(start_script ? start_script(*current->runner, entry) : current->runner->start(entry))) {
            if (!errors.contains(id))
                errors.insert(id, message("Could not start the isolated JavaScript plugin."));
            stop(id);
        }
        emit status_changed();
        return;
    }

    attempted_native.insert(id);
    QString error;
    current->native_loader = load_native_plugin(entry, error, &approvals);
    if (!current->native_loader) {
        errors.insert(id, error);
        emit status_changed();
        return;
    }
    current->native = qobject_cast<PluginV1 *>(current->native_loader->instance());
    if (!current->native) {
        errors.insert(id, current->native_loader->errorString());
        emit status_changed();
        return;
    }
    for (const auto &collection : collections)
        for (const auto &capability : capabilities)
            current->grants.insert(collection + "." + capability.first);
    current->native_host = std::make_unique<NativeHost>(
        [this, id, active](const QString &method, const QJsonObject &params, Completion reply) {
            if (!*active)
                reply(error_reply("not_ready"));
            else
                request(id, method, params, std::move(reply));
        });
    sessions.emplace(id, session);
    ++current->native_dispatch_depth;
    const auto unwind = qScopeGuard([&] {
        if (--current->native_dispatch_depth == 0 && current->native_stop_pending)
            stop_native(*current);
    });
    try {
        current->native->start(*current->native_host);
        current->ready = *active;
    } catch (...) {
        errors.insert(id, message("The native plugin failed to start."));
        stop(id);
    }
    emit status_changed();
}

void PluginManager::stop(const QString &id) {
    const auto position = sessions.find(id);
    if (position == sessions.end())
        return;
    auto session = std::move(position->second);
    sessions.erase(position);
    *session->active = false;
    if (loaded_background == session->package.digest)
        loaded_background.clear();
    catalog.cancel_inactive();
    if (session->runner)
        session->runner->stop();
    if (session->native)
        stop_native(*session);
    presentation.remove(session->package.id);
    emit status_changed();
}

void PluginManager::stop_native(Session &session) {
    session.native_host->disconnect();
    if (session.native_dispatch_depth > 0) {
        session.native_stop_pending = true;
        return;
    }
    session.native_stop_pending = false;
    try {
        session.native->stop();
    } catch (...) {
        errors.insert(session.package.id, message("The native plugin failed to stop."));
    }
}

void PluginManager::send_event(std::shared_ptr<Session> session, const QString &event, const QJsonObject &data) {
    if (!*session->active || profile_suspended || profile_invalidated)
        return;
    if (session->runner && session->ready)
        session->runner->send({{"event", event}, {"data", data}});
    if (session->native_host && session->ready) {
        ++session->native_dispatch_depth;
        const auto unwind = qScopeGuard([&] {
            if (--session->native_dispatch_depth == 0 && session->native_stop_pending)
                stop_native(*session);
        });
        try {
            session->native_host->deliver(event, data);
        } catch (...) {
            const auto id = session->package.id;
            QTimer::singleShot(0, this, [this, id, active = session->active] {
                if (*active) {
                    errors.insert(id, message("The native plugin event handler failed."));
                    stop(id);
                }
            });
        }
    }
}

void PluginManager::request(const QString &id, const QString &method, const QJsonObject &params, Completion complete) {
    const auto position = sessions.find(id);
    if (position == sessions.end() || profile_invalidated || profile_suspended) {
        complete(error_reply("not_ready"));
        return;
    }
    auto &session = *position->second;
    if (method == "describe") {
        if (!params.isEmpty()) {
            complete(error_reply("invalid_input"));
            return;
        }
        auto info = foradeck::plugin_api::describe();
        QStringList granted;
        for (const auto &collection : collections)
            for (const auto &capability : capabilities) {
                const auto key = collection + "." + capability.first;
                if (supports_capability(collection, capability.first) && session.grants.contains(key))
                    granted.append(key);
            }
        info.insert("grants", QJsonArray::fromStringList(granted));
        info.insert("language", interface_language);
        complete({{"result", info}});
        return;
    }
    if (method.startsWith("ui.")) {
        const auto result = presentation.publish(id, method, params, session.package.icon);
        complete(result);
        return;
    }
    if (session.runner && method.contains(".propose")) {
        if (session.interaction.hasExpired()) {
            complete(error_reply("interaction_required"));
            return;
        }
        session.interaction = QDeadlineTimer();
    }
    catalog.call(method, params, session.grants, session.active, std::move(complete),
                 session.package.display_name(interface_language) + " (" + session.package.id + ")");
}

PluginManager::change_result PluginManager::set_enabled(const QString &id, const bool enabled,
                                                        const std::function<bool()> &current) {
    const auto index = std::ranges::find(packages, id, &plugin_package::id);
    if (index == packages.end() || !index->error.isEmpty() || !can_install()) {
        emit status_changed();
        return {};
    }
    const auto package = *index;
    const auto enabled_key = setting_key(package, "enabled");
    QVariantMap changes{{enabled_key, enabled}};
    if (enabled && !approved(package)) {
        if (package.kind == plugin_kind::native) {
            QMessageBox consent(QMessageBox::Warning, message("Trust native plugin"),
                                message("Enable %1 only if you trust its author. Its code runs with access to your "
                                        "profile, files and system, using Fora.Deck's permissions.")
                                    .arg(package.display_name(interface_language)),
                                QMessageBox::Yes | QMessageBox::Cancel, &window);
            consent.setProperty("foradeckPluginProtected", true);
            consent.setTextFormat(Qt::PlainText);
            consent.setDefaultButton(QMessageBox::Cancel);
            consent.setEscapeButton(QMessageBox::Cancel);
            if (consent.exec() != QMessageBox::Yes || !can_install()) {
                emit status_changed();
                return {};
            }
        }
        changes.insert(setting_key(package, "grants"), QVariant{});
        changes.insert(setting_key(package, "digest"), package.digest.toHex());
    }
    if (current && !current())
        return {};
    if (package.kind == plugin_kind::javascript && !enabled)
        stop(id);
    if (!save_approvals(changes)) {
        // Keep the durable value visible for a retry. The error blocks automatic restart.
        const auto failure = message("Could not save plugin settings. Check the settings again after restarting.");
        errors.insert(id, failure);
        service.notify(failure);
        emit status_changed();
        return {.running = sessions.contains(id), .failed = true};
    }
    errors.remove(id);
    if (package.kind == plugin_kind::javascript) {
        if (enabled)
            synchronize();
    } else {
        attempted_native.insert(id);
    }
    emit status_changed();
    return {.saved = true, .running = sessions.contains(id)};
}

void PluginManager::edit_permissions(const plugin_package &package, QWidget *parent) {
    if (!can_install()) {
        service.notify(message("Could not save plugin permissions."));
        return;
    }
    QDialog dialog(parent);
    dialog.setObjectName("plugin_permissions");
    dialog.setWindowTitle(message("Plugin permissions"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *title = plain_label(package.display_name(interface_language));
    title->setProperty("subheading", true);
    layout->addWidget(title);

    auto *tabs = new QTabBar;
    tabs->setObjectName("application_options_tabs");
    tabs->setDrawBase(false);
    tabs->setExpanding(false);
    tabs->addTab(message("Presets"));
    tabs->addTab(message("Manual"));
    layout->addWidget(tabs);
    auto *pages = new QStackedWidget;
    auto *pages_scroll = ui_helpers::scroll(pages);
    pages_scroll->setFrameShape(QFrame::NoFrame);
    layout->addWidget(pages_scroll, 1);
    connect(tabs, &QTabBar::currentChanged, pages, &QStackedWidget::setCurrentIndex);
    connect(tabs, &QTabBar::currentChanged, pages_scroll,
            [pages_scroll] { pages_scroll->verticalScrollBar()->setValue(0); });

    auto *presets = new QWidget;
    auto *preset_layout = new QVBoxLayout(presets);
    preset_layout->setContentsMargins(0, 0, 0, 0);
    auto *preset = new QComboBox;
    preset->setObjectName("permission_preset");
    preset->setPlaceholderText(message("Custom permissions"));
    preset->addItem(message("No catalog access"));
    preset->addItem(message("Read basic data"));
    preset->addItem(message("Read basic data and propose edits"));
    ui_helpers::field(preset_layout, message("Permission preset"), preset);
    preset_layout->addWidget(plain_label(message(
        "Presets cover all collections. Sensitive details, changes to launch targets and removals are available "
        "in Manual. Fora.Deck asks for confirmation before applying each proposed change.")));
    preset_layout->addStretch();
    pages->addWidget(presets);

    auto *manual = new QWidget;
    auto *manual_layout = new QVBoxLayout(manual);
    manual_layout->setContentsMargins(0, 0, 0, 0);
    auto *collection_choice = new QComboBox;
    collection_choice->setObjectName("permission_collection");
    ui_helpers::field(manual_layout, message("Collection"), collection_choice);
    auto *collection_pages = new QStackedWidget;
    manual_layout->addWidget(collection_pages, 1);
    connect(collection_choice, &QComboBox::currentIndexChanged, collection_pages, &QStackedWidget::setCurrentIndex);
    pages->addWidget(manual);

    auto draft = grants(package);
    QList<QSet<QString>> preset_grants(3);
    QHash<QString, QCheckBox *> controls;
    for (const auto &collection : collections) {
        collection_choice->addItem(collection_name(collection), collection);
        auto *collection_page = new QWidget;
        auto *collection_layout = new QVBoxLayout(collection_page);
        collection_layout->setContentsMargins(0, 0, 0, 0);
        for (const auto &[capability, label] : capabilities) {
            if (!supports_capability(collection, capability))
                continue;
            const auto key = collection + "." + capability;
            auto *control = new QCheckBox(message(label));
            control->setObjectName(key);
            controls.insert(key, control);
            collection_layout->addWidget(control);
            if (capability == "read")
                preset_grants[1].insert(key);
            if (capability == "read" || capability == "edit")
                preset_grants[2].insert(key);
        }
        collection_layout->addStretch();
        collection_pages->addWidget(collection_page);
    }

    const auto update_preset = [&] { preset->setCurrentIndex(static_cast<int>(preset_grants.indexOf(draft))); };
    for (auto it = controls.cbegin(); it != controls.cend(); ++it) {
        const auto key = it.key();
        it.value()->setChecked(draft.contains(key));
        connect(it.value(), &QCheckBox::toggled, &dialog, [&, key](const bool checked) {
            if (checked)
                draft.insert(key);
            else
                draft.remove(key);
            update_preset();
        });
    }
    update_preset();
    connect(preset, &QComboBox::activated, &dialog, [&](const int index) {
        draft = preset_grants.at(index);
        for (auto it = controls.cbegin(); it != controls.cend(); ++it) {
            const QSignalBlocker blocker(it.value());
            it.value()->setChecked(draft.contains(it.key()));
        }
    });

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Save)->setText(message("Save"));
    buttons->button(QDialogButtonBox::Save)->setProperty("primary", true);
    buttons->button(QDialogButtonBox::Cancel)->setText(message("Cancel"));
    auto *warning = plain_label({});
    warning->setObjectName("plugin_permissions_error");
    warning->setProperty("status_kind", "warning");
    warning->hide();
    layout->addWidget(warning);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto failure = set_grants(package, draft);
        if (failure.isEmpty()) {
            dialog.accept();
            return;
        }
        warning->setText(failure);
        warning->show();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    presentation.apply_palette(&dialog);
    const auto available = dialog.screen()->availableGeometry().size() - QSize(32, 64);
    dialog.resize(QSize(appearance::scaled(service.settings, 540), appearance::scaled(service.settings, 300))
                      .boundedTo(available));
    dialog.exec();
}

QString PluginManager::set_grants(const plugin_package &package, const QSet<QString> &values) {
    const auto entry = std::ranges::find(packages, package.id, &plugin_package::id);
    if (entry == packages.end() || entry->digest != package.digest || !approved(*entry) ||
        entry->manifest_path != package.manifest_path || entry->kind != plugin_kind::javascript)
        return message("Plugin files changed. Review the package before enabling it.");
    const auto previous = grants(*entry);
    if (values == previous && !errors.contains(package.id))
        return {};
    const bool revoking = !values.contains(previous);
    if (!can_install() ||
        !save_approvals({{setting_key(package, "grants"), QStringList(values.cbegin(), values.cend())}})) {
        const auto failure = message("Could not save plugin permissions. Check the settings again after restarting.");
        if (revoking) {
            // Block queued synchronization until a successful retry, even after the profile becomes idle.
            errors.insert(package.id, failure);
            stop(package.id);
        }
        emit status_changed();
        return failure;
    }
    errors.remove(package.id);
    stop(package.id);
    synchronize();
    emit status_changed();
    return {};
}

void PluginManager::update_presentation() {
    const auto selected = selected_theme();
    presentation.choose_theme(selected);
    const auto session = sessions.find(selected);
    const auto digest = session != sessions.end() && presentation.accepts_background(selected) && !service.safe_mode()
                            ? session->second->package.digest
                            : QByteArray{};
    if (loaded_background != digest) {
        loaded_background = digest;
        const auto path = digest.isEmpty() ? QString{} : plugin_background::copy_path(profile_directory, selected);
        presentation.set_background_image(selected, plugin_background::read_image(path, digest));
    }
    for (const auto &region : presentation.regions())
        presentation.choose_region(region, approvals.value("appearance/regions/" + region).toString());
}

void PluginManager::choose_background(const plugin_package &package) {
    const auto current = sessions.find(package.id);
    if (!can_install() || current == sessions.end() || current->second->package.digest != package.digest ||
        !presentation.accepts_background(package.id) || !approved(package))
        return;
    auto *picker =
        new QFileDialog(&window, message("Choose a theme background"), {}, message("Pictures (*.png *.jpg *.jpeg)"));
    picker->setProperty("foradeckPluginProtected", true);
    picker->setAttribute(Qt::WA_DeleteOnClose);
    picker->setFileMode(QFileDialog::ExistingFile);
    connect(picker, &QFileDialog::fileSelected, this,
            [this, package, active = current->second->active](const QString &path) {
                if (!*active || !can_install() || !approved(package) || !presentation.accepts_background(package.id))
                    return;
                const auto image = plugin_background::read_image(path);
                if (image.isNull()) {
                    service.notify(
                        message("Choose a valid PNG or JPEG up to 16 MiB, 8192 pixels per side and 24 megapixels."));
                    return;
                }
                const auto copy = plugin_background::copy_path(profile_directory, package.id, true);
                if (QFileInfo(copy) == QFileInfo(path) || !plugin_background::save_image(copy, image, package.digest)) {
                    service.notify(message("Could not save the background. Check the profile folder and free space."));
                    return;
                }
                if (selected_theme() == package.id) {
                    loaded_background = package.digest;
                    presentation.set_background_image(package.id, image);
                }
                emit status_changed();
                service.notify(message("Theme background saved."));
            });
    picker->open();
}

void PluginManager::clear_background(const plugin_package &package) {
    if (!can_install())
        return;
    const auto path = plugin_background::copy_path(profile_directory, package.id);
    if (!plugin_background::remove_copy(path)) {
        service.notify(message("Could not remove the background copy."));
        return;
    }
    if (loaded_background == package.digest)
        presentation.set_background_image({}, {});
    emit status_changed();
    service.notify(message("Background copy removed. The original picture is unchanged."));
}

QWidget *PluginManager::create_page(QWidget *parent) {
    auto *page = new PluginPage(service.settings, parent);
    auto *layout = new QVBoxLayout(page->installed);
    layout->setContentsMargins(0, 0, 0, 0);
    const int gap = appearance::scaled(service.settings, 12);
    auto *reload = page->reload;
    auto *add = page->add;
    connect(page->authoring, &QPushButton::clicked, this, [this, page] { show_authoring_tools(service, page); });
    connect(reload, &QPushButton::clicked, page, [this, page] {
        refresh();
        if (page->tabs->currentIndex() == 1)
            market.refresh();
    });
    connect(add, &QPushButton::clicked, this, [this, page] {
        const auto path =
            QFileDialog::getOpenFileName(page, message("Select a plugin manifest"), {}, message("JSON files (*.json)"));
        add_external_manifest(path);
    });
    if (service.safe_mode())
        layout->addWidget(plain_label(message("Safe mode skips all plugins. You can disable modules here."), page));
    auto *management = new QWidget(page->installed);
    auto *body = page->body;
    management->setLayout(body);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(gap);
    auto *list = new QListWidget(management);
    list->setItemDelegate(new PluginListDelegate(list));
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setObjectName("plugin_list");
    list->setProperty("rounded_surface", true);
    list->setTextElideMode(Qt::ElideRight);
    list->setMinimumWidth(appearance::scaled(service.settings, 188));
    list->setMinimumHeight(appearance::scaled(service.settings, 86));
    list->setAccessibleName(message("Installed plugins"));
    body->addWidget(list, 1);
    auto *details_area = new QScrollArea(management);
    details_area->setObjectName("plugin_details");
    details_area->setProperty("rounded_surface", true);
    details_area->setWidgetResizable(true);
    body->addWidget(details_area, 2);
    layout->addWidget(management, 1);
    auto *comparison = plugin_type_comparison(service.settings, page);
    layout->addWidget(comparison, 1);

    const auto show_details = [=, this] {
        // A click can rebuild this page. Defer destruction until the current signal unwinds.
        if (auto *old = details_area->takeWidget())
            old->deleteLater();
        auto *details = new QWidget;
        details_area->setWidget(details);
        auto *content = new QVBoxLayout(details);
        content->setContentsMargins(16, 16, 16, 16);
        content->setSpacing(10);
        const auto *selected = list->currentItem();
        if (selected) {
            const auto path = selected->data(Qt::UserRole).toString();
            const auto match = std::ranges::find(packages, path, &plugin_package::manifest_path);
            if (match != packages.end()) {
                const auto &package = *match;
                const auto id = package.id;
                const bool native = package.kind == plugin_kind::native;
                const bool enabled = approved(package) && approvals.value(setting_key(package, "enabled")).toBool();
                const bool running = sessions.contains(id);
                const auto current_error = package.error.isEmpty() ? errors.value(id) : package.error;
                const bool managed =
                    package.error.isEmpty() && !package.digest.isEmpty() &&
                    approvals.value(setting_key(package, "market_digest")).toByteArray() == package.digest.toHex() &&
                    path == QDir(QFileInfo(profile_directory).canonicalFilePath())
                                .filePath("addons/" + id + "/manifest.json");
                const auto author =
                    managed ? approvals.value(setting_key(package, "market_author")).toString() : QString{};
                auto *summary_row = new QHBoxLayout;
                summary_row->setSpacing(gap);
                summary_row->addWidget(plugin_icon(package, gap * 4));
                auto *identity = new QVBoxLayout;
                identity->setSpacing(4);
                identity->addWidget(label(selected->text(), "application_title"));
                QStringList metadata;
                if (!author.isEmpty())
                    metadata.append(message("Listed author: %1").arg(author));
                if (package.error.isEmpty() || native)
                    metadata.append(trust_label(package.kind));
                if (!package.version.isEmpty())
                    metadata.append(message("Version %1").arg(package.version));
                if (!metadata.isEmpty()) {
                    auto *summary = plain_label(metadata.join(QStringLiteral("  ·  ")));
                    summary->setProperty("muted", true);
                    identity->addWidget(summary);
                }
                summary_row->addLayout(identity, 1);
                content->addLayout(summary_row);
                if (managed)
                    content->addWidget(market_badge(), 0, Qt::AlignLeft);
                content->addSpacing(4);
                content->addWidget(divider());
                auto *toggle = new QCheckBox(native ? message("Enable after restart") : message("Enabled"), details);
                toggle->setChecked(enabled);
                toggle->setEnabled(can_install() && package.error.isEmpty() && (!service.safe_mode() || enabled));
                connect(toggle, &QCheckBox::toggled, this, [this, id](bool value) { set_enabled(id, value); });
                auto *activation = new QHBoxLayout;
                activation->addWidget(toggle);
                activation->addStretch();
                if (running) {
                    auto *state = plain_label(message("Running"));
                    state->setProperty("status_kind", "running");
                    activation->addWidget(state);
                }
                content->addLayout(activation);
                if (native && enabled != running)
                    content->addWidget(plain_label(message("Restart to apply the change.")));
                if (!current_error.isEmpty()) {
                    auto *warning = plain_label(current_error);
                    warning->setProperty("status_kind", "warning");
                    content->addWidget(warning);
                }
                if ((!package.theme_name.isEmpty() || presentation.themes().contains(id)) && current_error.isEmpty() &&
                    selected_theme() != id)
                    content->addWidget(
                        label(enabled ? message("Select this theme in Settings → Appearance.")
                                      : message("After enabling, select the theme in Settings → Appearance."),
                              "muted"));
                if (!native && approved(package)) {
                    auto *permissions = ui_helpers::button(message("Permissions…"), nullptr, "lock");
                    permissions->setObjectName("edit_plugin_permissions");
                    permissions->setEnabled(can_install());
                    connect(permissions, &QPushButton::clicked, this,
                            [this, package, page] { edit_permissions(package, page); });
                    content->addWidget(permissions, 0, Qt::AlignLeft);
                }
                const bool accepts_image = running && presentation.accepts_background(id) && approved(package);
                const auto copy = plugin_background::copy_path(profile_directory, package.id);
                const bool has_image = !copy.isEmpty() && QFileInfo::exists(copy);
                if (accepts_image || has_image) {
                    content->addWidget(divider());
                    content->addWidget(label(message("Theme background"), "subheading"));
                    content->addWidget(label(message("Fora.Deck stores a local copy for this version of the plugin. "
                                                     "JavaScript cannot read the picture or its path."),
                                             "muted"));
                    auto *controls = new ui_helpers::AdaptiveToolbar;
                    if (accepts_image) {
                        auto *choose = ui_helpers::button(
                            has_image ? message("Change picture…") : message("Choose picture…"), nullptr, "file");
                        choose->setObjectName("choose_plugin_background");
                        choose->setEnabled(can_install());
                        connect(choose, &QPushButton::clicked, this, [this, package] { choose_background(package); });
                        controls->addWidget(choose);
                    }
                    if (has_image) {
                        auto *clear = ui_helpers::button(message("Remove copy"), "quiet", "trash");
                        clear->setObjectName("clear_plugin_background");
                        clear->setEnabled(can_install());
                        connect(clear, &QPushButton::clicked, this, [this, package] { clear_background(package); });
                        controls->addWidget(clear);
                    }
                    content->addLayout(controls);
                }
                if (auto *panel = presentation.create_panel(id, details))
                    content->addWidget(panel);
                content->addSpacing(4);
                content->addWidget(divider());
                const bool missing_entry = selected->data(Qt::UserRole + 4).toBool();
                content->addWidget(label(
                    managed || missing_entry ? message("Plugin market") : message("Local manifest"), "subheading"));
                auto *location = plain_label(QDir::toNativeSeparators(path));
                location->setProperty("caption", true);
                location->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
                content->addWidget(location);
                if (managed) {
                    auto *remove = ui_helpers::button(message("Uninstall"), "quiet", "trash");
                    remove->setObjectName("uninstall_plugin");
                    remove->setEnabled(can_install());
                    connect(remove, &QPushButton::clicked, page, [this, package] { uninstall(package); });
                    content->addWidget(remove, 0, Qt::AlignLeft);
                } else if (missing_entry) {
                    auto *restore = ui_helpers::button(message("Find original version in market"), "quiet", "refresh");
                    restore->setObjectName("restore_plugin");
                    restore->setEnabled(can_install());
                    connect(restore, &QPushButton::clicked, page, [page, id] { page->find_in_market(id); });
                    content->addWidget(restore, 0, Qt::AlignLeft);
                } else if (approvals.value(external_manifests_key).toStringList().contains(path)) {
                    auto *remove = ui_helpers::button(message("Remove manifest from list"), "quiet", "trash");
                    remove->setObjectName("remove_plugin_manifest");
                    remove->setEnabled(can_install());
                    connect(remove, &QPushButton::clicked, this, [this, path] {
                        const bool running_native = std::ranges::any_of(sessions, [&](const auto &entry) {
                            const auto &active = entry.second->package;
                            return active.kind == plugin_kind::native && active.manifest_path == path;
                        });
                        auto paths = approvals.value(external_manifests_key).toStringList();
                        if (paths.removeAll(path) && save_external_manifests(paths) && running_native)
                            service.notify(message("Restart to apply the change."));
                    });
                    content->addWidget(remove, 0, Qt::AlignLeft);
                }
            }
        }

        auto *appearance = new QFormLayout;
        const auto choice = [&](const QString &label, const QString &setting, const QStringList &providers) {
            if (providers.isEmpty())
                return;
            auto *selector = new QComboBox(details);
            selector->setAccessibleName(label);
            selector->addItem(message("Built-in"), QString{});
            for (const auto &provider : providers)
                selector->addItem(provider, provider);
            selector->setCurrentIndex(qMax(0, selector->findData(approvals.value(setting))));
            connect(selector, &QComboBox::activated, this, [this, selector, setting](int) {
                const auto previous = approvals.value(setting);
                if (!can_install() || !save_approvals({{setting, selector->currentData()}})) {
                    selector->setCurrentIndex(qMax(0, selector->findData(previous)));
                    service.notify(
                        message("Could not save plugin settings. Check the settings again after restarting."));
                    return;
                }
                update_presentation();
            });
            appearance->addRow(label, selector);
        };
        for (const auto &region : presentation.regions())
            choice(region, "appearance/regions/" + region, presentation.providers(region));
        const bool has_packages = list->count() > 0;
        list->setVisible(has_packages);
        management->setVisible(has_packages || appearance->rowCount() > 0);
        layout->setStretchFactor(management, has_packages ? 1 : 0);
        comparison->setVisible(!has_packages);
        content->addLayout(appearance);
        content->addStretch();
    };
    connect(list, &QListWidget::currentRowChanged, page, show_details);
    const auto update_list = [=, this] {
        add->setEnabled(can_install());
        const auto selected = !page->selection.isEmpty() ? std::exchange(page->selection, QString{})
                              : list->currentItem()      ? list->currentItem()->data(Qt::UserRole).toString()
                                                         : QString{};
        const QSignalBlocker block(list);
        list->clear();
        int selected_row = 0;
        for (const auto &entry : packages) {
            const QFileInfo manifest(entry.manifest_path);
            const auto fallback =
                manifest.fileName() == "manifest.json" ? manifest.dir().dirName() : manifest.fileName();
            const auto name = entry.display_name(interface_language);
            auto *item = new QListWidgetItem(name.isEmpty() ? fallback : name, list);
            item->setToolTip(item->text().toHtmlEscaped());
            item->setData(Qt::UserRole, entry.manifest_path);
            if (entry.icon.isNull())
                item->setData(Qt::UserRole + 1, entry.theme_name.isEmpty() ? "plugin" : "palette");
            else
                item->setIcon(QIcon(QPixmap::fromImage(entry.icon)));
            const auto state = !entry.error.isEmpty() || errors.contains(entry.id) ? message("Error")
                               : sessions.contains(entry.id)                       ? message("Running")
                               : approved(entry) && approvals.value(setting_key(entry, "enabled")).toBool()
                                   ? message("Enabled")
                                   : message("Disabled");
            item->setData(Qt::UserRole + 2,
                          (entry.kind == plugin_kind::javascript ? QStringLiteral("JS") : QStringLiteral("C++")) +
                              "  ·  " + state);
            item->setData(Qt::UserRole + 3, entry.id);
            item->setData(Qt::UserRole + 4, can_restore(entry));
            item->setData(Qt::AccessibleDescriptionRole, state);
            if (entry.manifest_path == selected)
                selected_row = list->count() - 1;
        }
        if (list->count())
            list->setCurrentRow(selected_row);
        show_details();
        page->render_market();
    };
    connect(this, &PluginManager::status_changed, page, update_list, Qt::QueuedConnection);
    connect(&service, &DesktopService::profile_state_changed, page, update_list);
    connect(this, &PluginManager::installed, page, [page](const QString &path) {
        page->selection = path;
        if (page->tabs->currentIndex() == 1)
            page->tabs->setCurrentIndex(0);
    });
    setup_market(page, market, list, interface_language, service.settings);
    update_list();
    presentation.apply_palette(page);
    return page;
}
