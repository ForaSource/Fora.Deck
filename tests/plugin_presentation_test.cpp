#include <QBuffer>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDragEnterEvent>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QHeaderView>
#include <QHelpEvent>
#include <QHoverEvent>
#include <QInputDialog>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyleOptionButton>
#include <QSystemTrayIcon>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTextDocument>
#include <QTextEdit>
#include <QTimer>
#include <QToolTip>
#include <QTranslator>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "appearance.h"
#include "Database.h"
#include "desktop_fixture.h"
#include "DesktopService.h"
#include "MainWindow.h"
#include "plugin_background.h"
#include "PluginPresentation.h"
#include "SearchOverlay.h"
#include "SearchResults.h"

class PluginPresentationTest final : public QObject {
    Q_OBJECT

    static QPushButton *page_action(const QWidget *parent, const QString &caption) {
        for (auto *button : parent->findChildren<QPushButton *>())
            if (button->accessibleName() == caption)
                return button;
        return nullptr;
    }

    static QLabel *page_label(const QWidget *parent, const QString &text) {
        for (auto *label : parent->findChildren<QLabel *>())
            if (label->text() == text)
                return label;
        return nullptr;
    }

private slots:
    void layout_preserves_host_items_and_restores_defaults();
    void theme_excludes_protected_controls_and_child_windows();
    void red_palette_themes_header_and_secondary_text_then_restores();
    void red_palette_themes_library_chrome_data();
    void red_palette_themes_library_chrome();
    void red_palette_themes_hover_and_dialog_contents();
    void theme_colors_navigation_marker_and_favorite_stars();
    void theme_colors_icons_and_replaces_branding();
    void plugin_search_icon_tracks_theme_changes();
    void selected_plugin_row_keeps_contrast_and_rounded_focus();
    void theme_colors_drop_zone_and_prompt_in_both_add_dialogs();
    void theme_separates_windows_menus_and_tooltips();
    void palette_themes_native_control_states();
    void rejected_panel_keeps_working_description();
    void atomic_publication_and_per_side_margins();
    void bounded_panel_controls_emit_only_current_interactions();
    void live_panel_updates_preserve_focus_and_ignore_bad_batches();
    void sidebar_pages_are_scoped_and_atomic();
    void sidebar_page_reflows_cards_and_actions();
    void sidebar_page_updates_cards_in_place();
    void sidebar_icons_change_independently_of_page_contents();
    void sidebar_navigation_tracks_active_page();
    void invalid_controls_preserve_panel();
    void custom_palette_roles_and_corners();
    void theme_overrides_only_the_registered_region();
    void quick_search_keeps_glass_under_themed_controls_and_hover();
    void panel_reflow_and_transient_state_data();
    void panel_reflow_and_transient_state();
    void wallpaper_is_bounded_and_scoped_data();
    void wallpaper_is_bounded_and_scoped();
    void picture_decoder_rejects_bad_sources_and_strips_metadata();
};

void PluginPresentationTest::picture_decoder_rejects_bad_sources_and_strips_metadata() {
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    const auto jpeg = profile.filePath("source.jpg");
    QImage photo(4000, 1000, QImage::Format_RGB32);
    photo.fill(Qt::green);
    photo.setText("Description", "hidden");
    QVERIFY(photo.save(jpeg));
    const auto decoded = plugin_background::read_image(jpeg);
    QCOMPARE(decoded.size(), QSize(2560, 640));
    QVERIFY(decoded.textKeys().isEmpty());
    const auto narrow = profile.filePath("narrow.png");
    QImage strip(1, 8193, QImage::Format_RGB32);
    strip.fill(Qt::white);
    QVERIFY(strip.save(narrow));
    QVERIFY(plugin_background::read_image(narrow).isNull());
    const auto copy = plugin_background::copy_path(profile.path(), "sample.visual", true);
    QVERIFY(!copy.isEmpty());
    QVERIFY(plugin_background::copy_path(profile.path(), "../file", true).isEmpty());
    QFile unrelated(copy);
    QVERIFY(unrelated.open(QIODevice::WriteOnly));
    QCOMPARE(unrelated.write("unrelated"), 9);
    unrelated.close();
    QVERIFY(!plugin_background::save_image(copy, decoded, QByteArray(32, 'x')));
    QCOMPARE(unrelated.size(), 9);
    QFile large(jpeg);
    QVERIFY(large.resize(16 * 1024 * 1024 + 1));
    QVERIFY(plugin_background::read_image(jpeg).isNull());
}

void PluginPresentationTest::live_panel_updates_preserve_focus_and_ignore_bad_batches() {
    PluginPresentation presentation;
    QWidget root;
    QVBoxLayout layout(&root);
    QJsonArray rows{
        QJsonObject{{"type", "label"}, {"id", "status"}, {"text", "Waiting"}},
        QJsonObject{{"type", "progress"}, {"id", "load"}, {"text", "Loaded"}, {"value", 0}},
        QJsonObject{{"type", "number"}, {"id", "limit"}, {"text", "Page size"}, {"min", 1}, {"max", 10}, {"value", 3}},
        QJsonObject{{"type", "button"}, {"id", "more"}, {"text", "More"}, {"enabled", false}}};
    QJsonObject panel{{"title", "Data"}, {"elements", rows}};
    const auto publish = [&] { return presentation.publish("a", "ui.panels.publish", {{"panel", panel}}); };
    QVERIFY(publish().contains("result"));
    auto *widget = presentation.create_panel("a", &root);
    QVERIFY(widget);
    layout.addWidget(widget);
    root.show();
    auto *number = widget->findChild<QSpinBox *>();
    auto *button = widget->findChild<QPushButton *>();
    auto *progress = widget->findChild<QProgressBar *>();
    QVERIFY(number && button && progress);
    number->setFocus();
    QCOMPARE(root.focusWidget(), number);
    QSignalSpy events(&presentation, &PluginPresentation::interaction);
    QSignalSpy rebuilds(&presentation, &PluginPresentation::changed);
    auto loaded = rows.at(1).toObject();
    loaded["value"] = 20;
    rows[1] = loaded;
    panel["elements"] = rows;
    QVERIFY(publish().contains("result"));
    QCOMPARE(progress->value(), 20);
    QJsonObject patch{{"load", QJsonObject{{"value", 75}}},
                      {"more", QJsonObject{{"enabled", true}}},
                      {"limit", QJsonObject{{"value", 7}}},
                      {"status", QJsonObject{{"text", "Active"}}}};
    const auto update = [&] { return presentation.publish("a", "ui.panels.update", {{"patch", patch}}); };
    QVERIFY(presentation.publish("other", "ui.panels.update", {{"patch", patch}}).contains("error"));
    QCOMPARE(progress->value(), 20);
    QVERIFY(update().contains("result"));
    QCOMPARE(progress->value(), 75);
    QCOMPARE(number->value(), 7);
    QVERIFY(button->isEnabled());
    QVERIFY(
        std::ranges::any_of(widget->findChildren<QLabel *>(), [](QLabel *label) { return label->text() == "Active"; }));
    patch["load"] = QJsonObject{{"value", 80}};
    patch["limit"] = QJsonObject{{"value", 11}};
    QVERIFY(update().contains("error"));
    patch.remove("limit");
    patch["missing"] = QJsonObject{{"enabled", false}};
    QVERIFY(update().contains("error"));
    patch.remove("missing");
    patch["more"] = QJsonObject{{"id", "other"}};
    QVERIFY(update().contains("error"));
    QCOMPARE(progress->value(), 75);
    QCOMPARE(number->value(), 7);
    QCOMPARE(root.focusWidget(), number);
    QVERIFY(events.isEmpty());
    QVERIFY(rebuilds.isEmpty());
    button->click();
    QCOMPARE(events.size(), 1);
}

void PluginPresentationTest::sidebar_pages_are_scoped_and_atomic() {
    PluginPresentation presentation;
    const QJsonObject control{{"type", "checkbox"}, {"id", "enabled"}, {"text", "Enabled"}, {"value", false}};
    const QJsonObject panel{{"title", "Settings"}, {"elements", QJsonArray{control}}};
    QJsonObject pages;
    for (int i = 0; i < 8; ++i)
        pages.insert(QString::number(i), panel);
    const auto publish = [&](const QString &owner, const QJsonObject &changes) {
        return presentation.publish(owner, "ui.publish", {{"changes", changes}});
    };
    QVERIFY(publish("first", {{"pages", pages}, {"panel", panel}}).contains("result"));
    QVERIFY(publish("second", {{"pages", QJsonObject{{"0", panel}}}}).contains("result"));
    QCOMPARE(presentation.pages().size(), 9);
    const QJsonObject extra{{"pages", QJsonObject{{"extra", panel}}}, {"panel", QJsonValue::Null}};
    QVERIFY(presentation.publish("first", "ui.validate", {{"changes", extra}}).contains("error"));
    QVERIFY(publish("first", extra).contains("error"));
    QVERIFY(publish("first", {{"pages", QJsonObject{{"0", QJsonValue::Null}, {"extra", panel}}}}).contains("result"));
    QCOMPARE(presentation.pages().size(), 9);

    QWidget root;
    QVERIFY(!presentation.create_panel("first", &root, "0"));
    const auto box = [&](const QString &owner, const QString &id) {
        auto *widget = presentation.create_panel(owner, &root, id);
        return widget ? widget->findChild<QCheckBox *>() : nullptr;
    };
    auto *details = box("first", {});
    auto *page = box("first", "extra");
    auto *neighbor = box("first", "1");
    auto *other = box("second", "0");
    QVERIFY(details && page && neighbor && other);
    const QJsonObject patch{{"enabled", QJsonObject{{"value", true}}}};
    const auto update = [&](const QString &id) {
        return presentation.publish("first", "ui.pages.update", {{"id", id}, {"patch", patch}});
    };
    QSignalSpy events(&presentation, &PluginPresentation::interaction);
    QVERIFY(update({}).contains("error"));
    QVERIFY(update("0").contains("error"));
    QVERIFY(update("extra").contains("result"));
    QVERIFY(page->isChecked() && !details->isChecked() && !neighbor->isChecked() && !other->isChecked());
    QVERIFY(events.isEmpty());
    page->click();
    QCOMPARE(events.size(), 1);
    QCOMPARE(events.first().first().toString(), "first");
    QCOMPARE(events.first().last().toJsonObject().value("page").toString(), "extra");
    details->click();
    QCOMPARE(events.size(), 2);
    QVERIFY(!events.last().last().toJsonObject().contains("page"));
    presentation.remove("first");
    QCOMPARE(presentation.pages().size(), 1);
    QVERIFY(!page->isEnabled() && !details->isEnabled() && other->isEnabled());
}

void PluginPresentationTest::sidebar_page_reflows_cards_and_actions() {
    PluginPresentation presentation;
    const QString token(200, 'W');
    const QJsonArray rows{QJsonObject{{"type", "card"}, {"title", "First"}, {"text", token}},
                          QJsonObject{{"type", "card"}, {"title", "Second"}},
                          QJsonObject{{"type", "card"}, {"title", "Third"}},
                          QJsonObject{{"type", "button"}, {"id", "back"}, {"text", "Back"}},
                          QJsonObject{{"type", "button"}, {"id", "next"}, {"text", "Next"}}};
    QJsonObject layout{{"columns", 3}, {"minColumnWidth", 220}, {"actions", "row"}, {"gap", 20}};
    QJsonObject page{{"title", "Overview"}, {"layout", layout}, {"elements", rows}};
    const auto publish = [&] {
        return presentation.publish("example", "ui.pages.publish", {{"id", "home"}, {"page", page}});
    };
    QVERIFY(publish().contains("result"));
    const auto revision = presentation.pages().first().revision;
    QScrollArea area;
    area.setWidgetResizable(true);
    area.setWidget(presentation.create_panel("example", area.viewport(), "home"));
    QVERIFY(area.widget());
    area.resize(1080, 500);
    area.show();
    const auto bounds = [&](const QWidget *item) {
        return QRect(item->mapTo(area.viewport(), QPoint()), item->size());
    };
    const auto cards = area.widget()->findChildren<QFrame *>("plugin_card");
    QCOMPARE(cards.size(), 3);
    QTRY_VERIFY(bounds(cards[0]).right() < bounds(cards[1]).left() &&
                bounds(cards[1]).right() < bounds(cards[2]).left());
    auto *back = page_action(area.widget(), "Back");
    auto *next = page_action(area.widget(), "Next");
    QVERIFY(back && next);
    QTRY_VERIFY(bounds(back).right() < bounds(next).left());
    QCOMPARE(bounds(next).left() - bounds(back).right() - 1, cards[1]->x() - cards[0]->geometry().right() - 1);

    area.resize(320, 260);
    QTRY_VERIFY(bounds(cards[0]).bottom() < bounds(cards[1]).top() &&
                bounds(cards[1]).bottom() < bounds(cards[2]).top());
    auto *text = page_label(cards[0], token);
    QVERIFY(text && text->heightForWidth(text->width()) > text->fontMetrics().height());
    QTRY_VERIFY(text->height() >= text->heightForWidth(text->width()));
    QCOMPARE(area.horizontalScrollBar()->maximum(), 0);
    QVERIFY(area.verticalScrollBar()->maximum() > 0);

    layout["actions"] = "stack";
    page["layout"] = layout;
    QVERIFY(publish().contains("result"));
    const auto stacked = presentation.pages().first().revision;
    QVERIFY(stacked != revision && !area.widget()->isEnabled());
    area.resize(1080, 500);
    area.setWidget(presentation.create_panel("example", area.viewport(), "home"));
    QVERIFY(area.widget());
    back = page_action(area.widget(), "Back");
    next = page_action(area.widget(), "Next");
    QVERIFY(back && next);
    QTRY_VERIFY(bounds(back).bottom() < bounds(next).top());
    page["title"] = "New overview";
    QVERIFY(publish().contains("result"));
    QVERIFY(presentation.pages().first().revision != stacked);

    // At the minimum track width, even the longest badge must leave room for the title.
    const QString badge(32, 'W');
    const QJsonObject card{{"type", "card"}, {"title", "Item"}, {"badge", badge}, {"icon", "app"}};
    page["badge"] = badge;
    page["layout"] = QJsonObject{{"columns", 2}, {"maxWidth", 360}, {"minColumnWidth", 160}, {"padding", 8}};
    page["elements"] = QJsonArray{card, card};
    QVERIFY(publish().contains("result"));
    area.setWidget(presentation.create_panel("example", area.viewport(), "home"));
    auto *title = page_label(area.widget(), "New overview");
    auto *name = page_label(area.widget(), "Item");
    QVERIFY(title && name);
    QTRY_VERIFY(title->width() >= 120 && name->width() >= 36);
    QCOMPARE(area.horizontalScrollBar()->maximum(), 0);
}

void PluginPresentationTest::sidebar_page_updates_cards_in_place() {
    PluginPresentation presentation;
    QWidget root;
    QVBoxLayout layout(&root);
    const QJsonArray rows{QJsonObject{{"type", "card"},
                                      {"id", "project"},
                                      {"title", "Project"},
                                      {"text", "Waiting"},
                                      {"value", "0"},
                                      {"badge", "Draft"},
                                      {"action", "Open"},
                                      {"enabled", false}},
                          QJsonObject{{"type", "card"}, {"id", "other"}, {"title", "Other"}},
                          QJsonObject{{"type", "stat"}, {"id", "count"}, {"text", "Pending"}, {"value", "3"}},
                          QJsonObject{{"type", "notice"}, {"id", "message"}, {"text", "Loading"}}};
    const QJsonObject page{{"title", "Overview"}, {"elements", rows}};
    QVERIFY(presentation.publish("example", "ui.pages.publish", {{"id", "home"}, {"page", page}}).contains("result"));
    auto *panel = presentation.create_panel("example", &root, "home");
    QVERIFY(panel);
    layout.addWidget(panel);
    root.show();
    QPointer<QFrame> card = panel->findChild<QFrame *>("plugin_card");
    auto *stat = panel->findChild<QFrame *>("plugin_stat");
    auto *notice = panel->findChild<QFrame *>("plugin_notice");
    QVERIFY(card && stat && notice);
    QPointer<QPushButton> action = page_action(card, "Open");
    QVERIFY(action && !action->isEnabled());
    QSignalSpy events(&presentation, &PluginPresentation::interaction);
    QSignalSpy rebuilds(&presentation, &PluginPresentation::pages_changed);
    const auto update = [&](const QJsonObject &patch) {
        return presentation.publish("example", "ui.pages.update", {{"id", "home"}, {"patch", patch}});
    };
    const QJsonObject patch{
        {"project",
         QJsonObject{{"title", "Release"}, {"text", "Ready"}, {"value", "100%"}, {"badge", "Done"}, {"enabled", true}}},
        {"count", QJsonObject{{"text", "Completed"}, {"value", "4"}}},
        {"message", QJsonObject{{"text", "All done"}}}};
    QVERIFY(update(patch).contains("result"));
    QVERIFY(card && card == panel->findChild<QFrame *>("plugin_card"));
    QVERIFY(action && action->isEnabled());
    for (const auto *text : {"Release", "Ready", "100%", "Done"})
        QVERIFY(page_label(card, text));
    QVERIFY(page_label(stat, "Completed") && page_label(stat, "4") && page_label(notice, "All done"));
    for (const auto *field : {"text", "value", "badge"}) {
        const QJsonObject invalid{{"project", QJsonObject{{"title", "Rejected"}, {"enabled", false}}},
                                  {"other", QJsonObject{{field, "New field"}}}};
        QVERIFY(update(invalid).contains("error"));
    }
    QVERIFY(rebuilds.isEmpty() && events.isEmpty());
    QVERIFY(card && page_label(card, "Release") && action && action->isEnabled());
    action->click();
    QCOMPARE(events.size(), 1);
    const QJsonObject expected{{"type", "click"}, {"page", "home"}, {"id", "project"}};
    QCOMPARE(events.first().last().toJsonObject(), expected);
}

void PluginPresentationTest::sidebar_icons_change_independently_of_page_contents() {
    PluginPresentation presentation;
    QImage package(24, 24, QImage::Format_ARGB32);
    package.fill(Qt::blue);
    const auto custom = [](Qt::GlobalColor color) {
        QImage image(24, 24, QImage::Format_ARGB32);
        image.fill(color);
        QBuffer bytes;
        if (!bytes.open(QIODevice::WriteOnly) || !image.save(&bytes, "PNG"))
            return QString{};
        return "data:image/png;base64," + QString::fromLatin1(bytes.data().toBase64());
    };
    const QJsonObject label{{"type", "label"}, {"id", "status"}, {"text", "Ready"}};
    const QJsonObject page{{"title", "Summary"}, {"elements", QJsonArray{label}}};
    const auto publish = [&](const QJsonObject &pages) {
        return presentation.publish("example", "ui.publish", {{"changes", QJsonObject{{"pages", pages}}}}, package);
    };
    auto first = page;
    first["icon"] = custom(Qt::red);
    auto second = page;
    second["icon"] = custom(Qt::green);
    QVERIFY(publish({{"a", first}, {"b", second}, {"c", page}}).contains("result"));
    const auto pages = presentation.pages();
    QCOMPARE(pages.size(), 3);
    const auto color = [&](const QString &section) {
        return presentation.pages().value(section).icon.pixmap(24, 24).toImage().pixelColor(12, 12);
    };
    const auto keys = pages.keys();
    QCOMPARE(color(keys[0]), QColor(Qt::red));
    QCOMPARE(color(keys[1]), QColor(Qt::green));
    QCOMPARE(color(keys[2]), QColor(Qt::blue));
    QSignalSpy changes(&presentation, &PluginPresentation::pages_changed);
    first["icon"] = "file:///icon.png";
    QVERIFY(publish({{"a", first}, {"b", page}}).contains("error"));
    QVERIFY(changes.isEmpty());
    QCOMPARE(color(keys[1]), QColor(Qt::green));
    const QJsonObject patch{{"status", QJsonObject{{"text", "Updated"}}}};
    QVERIFY(presentation.publish("example", "ui.pages.update", {{"id", "a"}, {"patch", patch}}, package)
                .contains("result"));
    QCOMPARE(color(keys[0]), QColor(Qt::red));
    QVERIFY(changes.isEmpty());
    QVERIFY(publish({{"a", page}}).contains("result"));
    QCOMPARE(changes.size(), 1);
    QCOMPARE(presentation.pages().first().revision, pages.first().revision);
    QCOMPARE(color(keys[0]), QColor(Qt::blue));
    QCOMPARE(color(keys[1]), QColor(Qt::green));
}

void PluginPresentationTest::sidebar_navigation_tracks_active_page() {
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    const auto translation = qEnvironmentVariable("FORADECK_TEST_TRANSLATION");
    QTranslator translator;
    if (!translation.isEmpty()) {
        QVERIFY(translator.load(translation));
        qApp->installTranslator(&translator);
    }
    DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
    service.settings.setValue("appearance/animations", false);
    service.settings.setValue("appearance/theme", translation.isEmpty() ? "light" : "dark");
    service.settings.setValue("onboarding/completed", true);
    service.settings.setValue("shortcuts/global", QString{});
    service.settings.setValue("shortcuts/overlay", QString{});
    MainWindow window(service);
    window.resize(980, 680);
    window.show();
    QTRY_VERIFY(service.is_ready());
    auto *presentation = service.findChild<PluginPresentation *>();
    auto *navigation = window.findChild<QScrollArea *>("navigation");
    auto *search = window.findChild<QWidget *>("search_bar");
    auto *details = window.findChild<QWidget *>("details");
    QVERIFY(presentation && navigation && search && details);
    const auto link = [&](const QString &section) -> QPushButton * {
        for (auto *button : navigation->findChildren<QPushButton *>())
            if (button->property("navigation_section").toString() == section && button->isVisible())
                return button;
        return nullptr;
    };
    auto *plugins = link("plugins");
    QVERIFY(plugins);
    const bool ru = !translation.isEmpty();
    const QJsonObject box{
        {"type", "checkbox"}, {"id", "focus"}, {"value", false}, {"text", ru ? "Режим фокусировки" : "Focus mode"}};
    const QJsonObject page{{"title", ru ? "Моя панель" : "My dashboard"}, {"elements", QJsonArray{box}}};
    const auto publish = [&](const QJsonObject &pages) {
        return presentation->publish("sample.tools", "ui.publish", {{"changes", QJsonObject{{"pages", pages}}}});
    };
    QVERIFY(publish({{"home", page}}).contains("result"));
    const auto home = presentation->pages().firstKey();
    QTRY_VERIFY(link(home) && link(home)->y() > plugins->y());
    auto *button = link(home);
    QCOMPARE(button->text(), page.value("title").toString());
    QCOMPARE(button->iconSize(), plugins->iconSize());
    plugins->click();
    // Qt tabs between groups and uses arrow keys inside an exclusive button group.
    QCOMPARE(plugins->nextInFocusChain(), button);
    plugins->setFocus(Qt::TabFocusReason);
    QTest::keyClick(plugins, Qt::Key_Down);
    QTRY_COMPARE(window.focusWidget(), button);
    QTest::keyClick(button, Qt::Key_Space);
    QCOMPARE(service.section(), home);
    QVERIFY(button->isChecked() && !plugins->isChecked() && !search->isVisible() && !details->isVisible());
    const auto visible_box = [&]() -> QCheckBox * {
        for (auto *panel : window.findChildren<QWidget *>("plugin_panel"))
            if (panel->isVisible())
                return panel->findChild<QCheckBox *>();
        return nullptr;
    };
    QTRY_VERIFY(visible_box());
    auto *original = visible_box();
    original->click();
    original->setFocus();
    auto second = page;
    second.insert("title", ru ? "Задачи" : "Tasks");
    QVERIFY(publish({{"tasks", second}}).contains("result"));
    QCOMPARE(window.focusWidget(), original);
    QCOMPARE(visible_box(), original);
    const auto tasks = presentation->pages().lastKey();
    QTRY_VERIFY(link(tasks));
    const QPointer<QCheckBox> small = visible_box();
    service.settings.setValue("appearance/text_scale", 150);
    emit service.appearance_changed();
    QTRY_VERIFY(visible_box() && visible_box() != small && visible_box()->isChecked());
    const QPointer<QCheckBox> large = visible_box();
    service.settings.setValue("appearance/text_scale", 100);
    emit service.appearance_changed();
    QTRY_VERIFY(visible_box() && visible_box() != large && visible_box()->isChecked());
    const auto directory = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
    if (!directory.isEmpty())
        QVERIFY(window.grab().save(QDir(directory).filePath(ru ? "sidebar-ru.png" : "sidebar-en.png")));
    link(tasks)->click();
    QVERIFY(visible_box() && !visible_box()->isChecked());
    link(home)->click();
    QVERIFY(visible_box() && visible_box()->isChecked());
    second["title"] = "A&B <Tools>";
    QVERIFY(publish({{"home", second}}).contains("result"));
    QCOMPARE(link(home), button);
    QVERIFY(button->isChecked() && button->shortcut().isEmpty() && !visible_box()->isChecked());
    QVERIFY(button->toolTip().contains("&lt;Tools&gt;"));
    QVERIFY(publish({{"home", QJsonValue::Null}}).contains("result"));
    QCOMPARE(service.section(), "plugins");
    QVERIFY(plugins->isChecked() && !link(home) && link(tasks));
    link(tasks)->click();
    presentation->remove("sample.tools");
    QCOMPARE(service.section(), "plugins");
    QVERIFY(!link(tasks) && plugins->isChecked());
    link("library")->click();
    QVERIFY(search->isVisible());
}

void PluginPresentationTest::wallpaper_is_bounded_and_scoped_data() {
    QTest::addColumn<QString>("scheme");
    QTest::newRow("dark") << QStringLiteral("dark");
    QTest::newRow("light") << QStringLiteral("light");
}

void PluginPresentationTest::wallpaper_is_bounded_and_scoped() {
    QFETCH(QString, scheme);
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    const auto path = profile.filePath("foradeck.db");
    {
        Database database(path);
        app_record record;
        record.name = "Background fixture";
        record.path = QCoreApplication::applicationFilePath();
        database.save_application(record);
    }
    DesktopService service(nullptr, profile.path(), path);
    service.settings.setValue("appearance/theme", scheme);
    service.settings.setValue("appearance/animations", false);
    service.settings.setValue("appearance/plugin_theme", "visual");
    MainWindow window(service);
    window.show();
    auto *presentation = service.findChild<PluginPresentation *>();
    auto *list = window.findChild<QTreeView *>("application_list");
    auto *cards = window.findChild<QListView *>("application_cards");
    auto *switch_view = window.findChild<QAction *>("library_cards");
    QVERIFY(presentation && list && cards && switch_view);
    QTRY_VERIFY(list->isVisible() && list->model()->rowCount() == 1);
    const auto pixel = [](QWidget *target, double x) {
        const auto image = target->grab().toImage();
        return image.pixelColor(qRound((image.width() - 1) * x), image.height() - 8);
    };
    const auto initial = pixel(list->viewport(), .1);
    const auto publish = [&](const QJsonObject &wallpaper) {
        return presentation->publish("visual", "ui.themes.publish", {{"theme", QJsonObject{{"wallpaper", wallpaper}}}});
    };
    const QJsonObject gradient{{"from", "#ff0000"}, {"to", "#0000ff"}, {"direction", "horizontal"}};
    QJsonObject wallpaper{{"area", "library"}, {"opacity", 60}, {"gradient", gradient}};
    QVERIFY(publish(wallpaper).contains("result"));
    const auto left = pixel(list->viewport(), .1);
    const auto right = pixel(list->viewport(), .9);
    QVERIFY(left.red() > right.red() && right.blue() > left.blue());
    for (const auto &bad : QJsonArray{QJsonObject{}, QJsonObject{{"image", "/path/to/image.png"}},
                                      QJsonObject{{"image", QJsonObject{{"url", "https://example.invalid"}}}},
                                      QJsonObject{{"image", QJsonObject{{"fit", "stretch"}}}},
                                      QJsonObject{{"image", QJsonObject{{"position", "anything"}}}},
                                      QJsonObject{{"gradient", QJsonObject{{"from", "red"}, {"to", "#ffff00"}}}},
                                      QJsonObject{{"gradient", gradient}, {"area", "permissions"}},
                                      QJsonObject{{"gradient", gradient}, {"opacity", 61}},
                                      QJsonObject{{"gradient", gradient}, {"opacity", 0.1}}}) {
        auto invalid = bad.toObject();
        QCOMPARE(publish(invalid).value("error").toObject().value("code").toString(), "invalid_input");
        QCOMPARE(pixel(list->viewport(), .1), left);
    }
    wallpaper["area"] = "navigation";
    QVERIFY(publish(wallpaper).contains("result"));
    QCOMPARE(pixel(list->viewport(), .1), initial);
    wallpaper["area"] = "both";
    wallpaper["image"] = QJsonObject{{"fit", "cover"}, {"position", "right"}};
    QVERIFY(publish(wallpaper).contains("result"));
    QCOMPARE(pixel(list->viewport(), .1), left);
    switch_view->trigger();
    QTRY_VERIFY(cards->isVisible());
    QVERIFY(pixel(cards->viewport(), .1).red() > pixel(cards->viewport(), .9).red());
    const auto directory = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
    if (!directory.isEmpty())
        QVERIFY(window.grab().save(QDir(directory).filePath("wallpaper-" + scheme + ".png")));
    presentation->remove("visual");
    QCOMPARE(pixel(cards->viewport(), .1), initial);
}

void PluginPresentationTest::theme_overrides_only_the_registered_region() {
    PluginPresentation presentation;
    QWidget view;
    QVBoxLayout layout(&view);
    QLabel base("Main");
    QLabel details("Details");
    QPushButton trust("Protected");
    trust.setProperty("foradeckPluginProtected", true);
    layout.addWidget(&base);
    layout.addWidget(&details);
    layout.addWidget(&trust);
    presentation.apply_region("library", &view);
    presentation.apply_region("details", &details);
    view.show();
    const auto trusted = trust.palette().color(QPalette::ButtonText);
    const QJsonObject light{{"background", "#ffffff"},
                            {"surface", "#f0f0f0"},
                            {"text", "#161616"},
                            {"accent", "#333366"},
                            {"accentText", "#ffffff"}};
    const QJsonObject dark{{"background", "#161616"},
                           {"surface", "#101010"},
                           {"text", "#fafafa"},
                           {"accent", "#ddddff"},
                           {"accentText", "#101010"}};
    const QJsonObject override_style{{"palette", dark}, {"font", QJsonObject{{"size", 22}}}};
    QJsonObject theme{{"palette", light}, {"regions", QJsonObject{{"details", override_style}}}};
    const auto publish = [&] { return presentation.publish("a", "ui.themes.publish", {{"theme", theme}}); };
    QVERIFY(publish().contains("result"));
    presentation.choose_theme("a");
    QTRY_COMPARE(details.palette().color(QPalette::WindowText), QColor("#fafafa"));
    QCOMPARE(details.font().pixelSize(), 22);
    QCOMPARE(base.palette().color(QPalette::WindowText), QColor("#161616"));
    QCOMPARE(trust.palette().color(QPalette::ButtonText), trusted);
    theme["regions"] = QJsonObject{{"host_palette", override_style}};
    QCOMPARE(publish().value("error").toObject().value("code").toString(), "unknown_region");
    theme["regions"] = QJsonObject{{"details", QJsonObject{{"palette", QJsonObject{{"text", "#ffffff"}}}}}};
    QCOMPARE(publish().value("error").toObject().value("code").toString(), "invalid_input");
    QCOMPARE(details.palette().color(QPalette::WindowText), QColor("#fafafa"));
    theme.remove("regions");
    QVERIFY(publish().contains("result"));
    QCOMPARE(details.palette().color(QPalette::WindowText), QColor("#161616"));
}

void PluginPresentationTest::quick_search_keeps_glass_under_themed_controls_and_hover() {
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    auto environment = fixture_environment();
    QColor backdrop("#783f38");
    environment.search_backdrop = [&](QWidget *, const QRect &) {
        QImage grid(16, 8, QImage::Format_RGB32);
        grid.fill(backdrop);
        return grid;
    };
    DesktopService service(nullptr, profile.path(), profile.filePath("library.sqlite"), nullptr,
                           std::move(environment));
    service.settings.setValue("appearance/animations", false);
    service.settings.setValue("appearance/theme", "dark");
    const auto palette = qApp->palette();
    const auto style = qApp->styleSheet();
    const auto font = qApp->font();
    const auto animations = qApp->property("foradeck_disable_animations");
    const auto restore = qScopeGuard([&] {
        qApp->setStyleSheet(style);
        qApp->setPalette(palette);
        qApp->setFont(font);
        qApp->setProperty("foradeck_disable_animations", animations);
    });
    appearance::apply(service.settings);
    QTRY_VERIFY(service.is_ready());
    app_record a;
    a.id = 1;
    a.name = "Editor";
    a.available = a.favorite = true;
    auto b = a;
    b.id = 2;
    b.name = "Notes";
    service.model.replace({a, b});
    PluginPresentation presentation(&service);
    SearchOverlay overlay(service);
    overlay.setAttribute(Qt::WA_DontShowOnScreen);
    overlay.show_search();
    auto *contents = overlay.findChild<QWidget *>("overlay_contents");
    auto *input = overlay.findChild<QLineEdit *>("overlay_search_input");
    auto *results = overlay.findChild<SearchResults *>();
    QVERIFY(contents && input && results);
    QCOMPARE(results->result_count(), 2);
    const auto original = input->palette().color(QPalette::Text);
    const QJsonObject popup{{"background", "#ffffff"},
                            {"surface", "#eeeeee"},
                            {"text", "#161616"},
                            {"accent", "#333366"},
                            {"accentText", "#ffffff"}};
    const QJsonObject region{{"background", "#15111d"},
                             {"surface", "#231a2e"},
                             {"text", "#f3ecfa"},
                             {"accent", "#bc94eb"},
                             {"accentText", "#251535"}};
    QJsonObject theme{{"surfaces", QJsonObject{{"popups", QJsonObject{{"palette", popup}}}}}};
    const auto publish = [&] { return presentation.publish("example", "ui.themes.publish", {{"theme", theme}}); };
    QVERIFY(publish().contains("result"));
    presentation.choose_theme("example");
    QTRY_COMPARE(input->palette().color(QPalette::Text), QColor("#161616"));
    QCOMPARE(PluginPresentation::widget_palette(*contents), popup);
    capture_widget(&overlay, "quick-search-popup.png");
    theme.insert("regions", QJsonObject{{"quick_search", QJsonObject{{"palette", region}}}});
    QVERIFY(publish().contains("result"));
    QTRY_COMPARE(input->palette().color(QPalette::Text), QColor("#f3ecfa"));
    QCOMPARE(PluginPresentation::widget_palette(*contents), region);
    QCOMPARE(PluginPresentation::widget_palette(*results), region);

    // Let Qt finish the theme layout before mapping viewport points into the window.
    QCoreApplication::processEvents();
    auto *viewport = results->viewport();
    const auto row = results->visualRect(results->model()->index(1, 0));
    const QPoint point(row.center().x(), row.top() + row.height() / 3);
    QVERIFY(viewport->rect().contains(point));
    const auto hover = [&](int index) {
        const auto pos = results->visualRect(results->model()->index(index, 0)).center();
        QHoverEvent move(QEvent::HoverMove, pos, viewport->mapToGlobal(pos), QPoint(-1, -1));
        QCoreApplication::sendEvent(viewport, &move);
        // Flush the graphics effect's pending update before sampling the composited widget.
        QCoreApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest);
        return overlay.grab().toImage();
    };
    const auto dpr = overlay.devicePixelRatioF();
    const auto body = viewport->mapTo(&overlay, point) * dpr;
    const auto edge = viewport->mapTo(&overlay, QPoint(point.x(), row.top())) * dpr;
    const auto themed = hover(0);
    capture_widget(&overlay, "quick-search-region.png");
    const auto warm = hover(1);
    capture_widget(&overlay, "quick-search-region-hover.png");
    QVERIFY(warm.pixelColor(body) != themed.pixelColor(body));
    QCOMPARE(warm.pixelColor(edge), themed.pixelColor(edge));
    overlay.hide();
    backdrop = QColor("#253452");
    overlay.show_search();
    QCoreApplication::processEvents();
    const auto cool = hover(1);
    for (const auto &sample : {input->mapTo(&overlay, input->rect().center()) * dpr, body}) {
        QVERIFY(warm.pixelColor(sample).red() > cool.pixelColor(sample).red());
        QVERIFY(warm.pixelColor(sample).blue() < cool.pixelColor(sample).blue());
    }

    presentation.remove("example");
    QTRY_COMPARE(input->palette().color(QPalette::Text), original);
    QVERIFY(PluginPresentation::widget_palette(*contents).isEmpty());
    QVERIFY(PluginPresentation::widget_palette(*results).isEmpty());
    QCoreApplication::processEvents();
    const auto plain = hover(0);
    const auto highlighted = hover(1);
    capture_widget(&overlay, "quick-search-restored-hover.png");
    QVERIFY(highlighted.pixelColor(body) != plain.pixelColor(body));
    QCOMPARE(highlighted.pixelColor(edge), plain.pixelColor(edge));
}

void PluginPresentationTest::panel_reflow_and_transient_state_data() {
    QTest::addColumn<QString>("mode");
    QTest::addColumn<int>("scale");
    QTest::newRow("dark") << QStringLiteral("dark") << 100;
    QTest::newRow("light") << QStringLiteral("light") << 150;
    QTest::newRow("large") << QStringLiteral("dark") << 200;
}

void PluginPresentationTest::panel_reflow_and_transient_state() {
    QFETCH(QString, mode);
    QFETCH(int, scale);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QSettings settings(directory.filePath("settings.ini"), QSettings::IniFormat);
    settings.setValue("appearance/theme", mode);
    settings.setValue("appearance/text_scale", scale);
    const auto old_palette = qApp->palette();
    const auto old_style = qApp->styleSheet();
    const auto old_font = qApp->font();
    const auto restore_appearance = qScopeGuard([&] {
        qApp->setStyleSheet(old_style);
        qApp->setPalette(old_palette);
        qApp->setFont(old_font);
    });
    appearance::apply(settings);
    const QString caption(80, 'W');
    const QJsonArray rows{QJsonObject{{"type", "label"}, {"text", QString(500, 'W')}},
                          QJsonObject{{"type", "checkbox"},
                                      {"text", "Показывать только избранные приложения на панели"},
                                      {"id", "favorite"},
                                      {"value", false}},
                          QJsonObject{{"type", "button"}, {"text", caption}, {"id", "next"}}};
    const QJsonObject panel{{"title", "Workspace settings"}, {"elements", rows}};
    PluginPresentation presentation;
    QWidget root;
    QVBoxLayout layout(&root);
    QVERIFY(presentation.publish("a", "ui.panels.publish", {{"panel", panel}}).contains("result"));
    auto *widget = presentation.create_panel("a", &root);
    QVERIFY(widget);
    layout.addWidget(widget);
    root.resize(320, 640);
    root.show();
    QCoreApplication::processEvents();
    QVERIFY(widget->minimumSizeHint().width() <= 300);
    QCOMPARE(root.width(), 320);
    auto *button = widget->findChild<QPushButton *>();
    auto *box = widget->findChild<QCheckBox *>();
    QVERIFY(button && box);
    QCOMPARE(button->accessibleName(), caption);
    QVERIFY(button->text().endsWith(QChar(0x2026)));
    box->click();
    // Rebuilding the details pane must not reset a value the plugin has already received.
    auto *rebuilt = presentation.create_panel("a", &root);
    QVERIFY(rebuilt->findChild<QCheckBox *>()->isChecked());
    QVERIFY(presentation.publish("a", "ui.panels.publish", {{"panel", panel}}).contains("result"));
    QVERIFY(!presentation.create_panel("a", &root)->findChild<QCheckBox *>()->isChecked());
}

void PluginPresentationTest::atomic_publication_and_per_side_margins() {
    PluginPresentation presentation;
    QWidget view;
    QVBoxLayout layout(&view);
    layout.setContentsMargins(2, 4, 6, 8);
    layout.setSpacing(5);
    presentation.apply_region("library", &view);
    presentation.choose_region("library", "a");
    const QJsonObject margins{{"left", 0}, {"top", 24}, {"right", 8}, {"bottom", 4}};
    const QJsonObject regions{{"library", QJsonObject{{"margins", margins}, {"spacing", 0}}}};
    const QJsonObject theme{{"font", QJsonObject{{"size", 16}}}};
    QJsonObject changes{{"layouts", regions}, {"theme", theme}};
    QSignalSpy updates(&presentation, &PluginPresentation::changed);
    QVERIFY(presentation.publish("a", "ui.validate", {{"changes", changes}}).contains("result"));
    QVERIFY(updates.isEmpty());
    QVERIFY(presentation.themes().isEmpty());
    QCOMPARE(layout.contentsMargins(), QMargins(2, 4, 6, 8));
    QVERIFY(presentation.publish("a", "ui.publish", {{"changes", changes}}).contains("result"));
    QCOMPARE(updates.size(), 1);
    QCOMPARE(layout.contentsMargins(), QMargins(0, 24, 8, 4));
    QCOMPARE(layout.spacing(), 0);
    changes["theme"] = QJsonValue::Null;
    for (const auto &invalid :
         {QJsonObject{{"margins", margins}, {"margin", 6}}, QJsonObject{{"margins", QJsonObject{{"right", 25}}}},
          QJsonObject{{"margins", QJsonObject{{"top", 1.5}}}}, QJsonObject{{"margins", QJsonObject{{"foo", 1}}}}}) {
        changes["layouts"] = QJsonObject{{"library", invalid}};
        const auto failure = presentation.publish("a", "ui.publish", {{"changes", changes}}).value("error").toObject();
        QCOMPARE(failure.value("code").toString(), "invalid_input");
        QVERIFY(failure.value("path").toString().startsWith("layouts.library"));
        QCOMPARE(presentation.themes(), QStringList{"a"});
        QCOMPARE(layout.contentsMargins(), QMargins(0, 24, 8, 4));
    }
    changes["layouts"] = QJsonObject{{"library", QJsonValue::Null}};
    QVERIFY(presentation.publish("b", "ui.publish", {{"changes", changes}}).contains("result"));
    QCOMPARE(updates.size(), 1);
    QVERIFY(presentation.publish("a", "ui.publish", {{"changes", changes}}).contains("result"));
    QVERIFY(presentation.themes().isEmpty());
    QCOMPARE(updates.size(), 2);
    QCOMPARE(layout.spacing(), 5);
    QCOMPARE(layout.contentsMargins(), QMargins(2, 4, 6, 8));
    QVERIFY(presentation.publish("a", "ui.themes.publish", {{"theme", QJsonValue::Null}}).contains("error"));
}

void PluginPresentationTest::bounded_panel_controls_emit_only_current_interactions() {
    PluginPresentation presentation;
    QWidget view;
    QVBoxLayout layout(&view);
    const QJsonArray options{QJsonObject{{"id", "en"}, {"text", "English"}},
                             QJsonObject{{"id", "ru"}, {"text", "Русский"}}};
    QJsonArray elements{
        QJsonObject{{"type", "heading"}, {"text", "Display"}},
        QJsonObject{{"type", "checkbox"}, {"text", "A & B"}, {"id", "flag"}, {"value", false}},
        QJsonObject{{"type", "select"}, {"text", "Language"}, {"id", "lang"}, {"options", options}, {"value", "en"}},
        QJsonObject{{"type", "number"}, {"text", "Size"}, {"id", "size"}, {"min", -1}, {"max", 3}, {"value", 2}},
        QJsonObject{{"type", "separator"}},
        QJsonObject{{"type", "progress"}, {"text", "Loaded"}, {"value", 100}},
        QJsonObject{{"type", "button"}, {"text", "Next"}, {"id", "next"}, {"enabled", false}}};
    QJsonObject panel{{"title", "Example"}, {"elements", elements}};
    QSignalSpy events(&presentation, &PluginPresentation::interaction);
    QVERIFY(presentation.publish("a", "ui.panels.publish", {{"panel", panel}}).contains("result"));
    auto *widget = presentation.create_panel("a", &view);
    QVERIFY(widget);
    layout.addWidget(widget);
    view.show();
    auto *flag = widget->findChild<QCheckBox *>();
    auto *combo = widget->findChild<QComboBox *>();
    auto *number = widget->findChild<QSpinBox *>();
    auto *progress = widget->findChild<QProgressBar *>();
    auto *button = widget->findChild<QPushButton *>();
    QVERIFY(flag && combo && number && progress && button);
    QCOMPARE(flag->accessibleName(), "A & B");
    QCOMPARE(combo->currentData().toString(), "en");
    QCOMPARE(progress->value(), 100);
    QVERIFY(!button->isEnabled());
    button->click();
    QVERIFY(events.isEmpty());
    QTest::keyClick(flag, Qt::Key_Space);
    QTest::keyClick(combo, Qt::Key_Down);
    QTest::keyClick(number, Qt::Key_Up);
    QTest::keyClick(number, Qt::Key_Up);
    QCOMPARE(events.size(), 3);
    for (const auto &event : events) {
        QCOMPARE(event.front().toString(), "a");
        QCOMPARE(event.at(1).toJsonObject().value("type").toString(), "change");
    }
    QCOMPARE(events[0][1].toJsonObject().value("value"), QJsonValue(true));
    QCOMPARE(events[1][1].toJsonObject().value("value").toString(), "ru");
    QCOMPARE(events[2][1].toJsonObject().value("value").toInt(), 3);
    QCOMPARE(events[2][1].toJsonObject().value("id").toString(), "size");
    panel["title"] = "Replacement";
    QVERIFY(presentation.publish("a", "ui.panels.publish", {{"panel", panel}}).contains("result"));
    QVERIFY(widget->isHidden());
    flag->click();
    number->setValue(0);
    QCOMPARE(events.size(), 3);
    QVERIFY(presentation.publish("a", "ui.publish", {{"changes", QJsonObject{{"panel", QJsonValue::Null}}}})
                .contains("result"));
    QVERIFY(!presentation.create_panel("a", &view));
}

void PluginPresentationTest::invalid_controls_preserve_panel() {
    PluginPresentation presentation;
    QWidget view;
    const QJsonObject box{{"type", "checkbox"}, {"text", "Only favorites"}, {"id", "filter"}, {"value", true}};
    const QJsonObject option{{"id", "a"}, {"text", "A"}};
    const QJsonObject choice{{"type", "select"}, {"text", "Pick"}, {"id", "pick"}, {"value", "b"}};
    QJsonObject panel{{"title", QStringLiteral("Фильтр \U0001F345")}, {"elements", QJsonArray{box}}};
    QVERIFY(presentation.publish("a", "ui.panels.publish", {{"panel", panel}}).contains("result"));
    auto *current = presentation.create_panel("a", &view);
    QVERIFY(current);
    auto duplicate = choice;
    duplicate["options"] = QJsonArray{option, option};
    duplicate["value"] = "a";
    auto missing = choice;
    missing["options"] = QJsonArray{option};
    const QJsonArray invalid{
        QJsonObject{{"type", "label"}, {"text", QStringLiteral("Tag\U000E007F")}},
        box,
        choice,
        duplicate,
        missing,
        QJsonObject{{"type", "progress"}, {"text", "Bad"}, {"value", 101}},
        QJsonObject{{"type", "number"}, {"text", "Bad"}, {"id", "n"}, {"min", 5}, {"max", 1}, {"value", 2}},
        QJsonObject{{"type", "button"}, {"text", "Bad"}, {"id", "btn"}, {"enabled", 1}},
        QJsonObject{{"type", "heading"}, {"text", QString(QChar(0x202e)) + "hidden"}},
        QJsonObject{{"type", "label"}, {"text", "item"}, {"style", "url(file:///abc)"}},
        QJsonObject{{"type", "password"}, {"id", "x"}}};
    for (const auto &element : invalid) {
        panel["elements"] = QJsonArray{box, element};
        const auto failure =
            presentation.publish("a", "ui.panels.publish", {{"panel", panel}}).value("error").toObject();
        QCOMPARE(failure.value("code").toString(), "invalid_input");
        QCOMPARE(failure.value("path").toString(), "panel.elements[1]");
        QVERIFY(!failure.value("reason").toString().isEmpty());
        QVERIFY(current->isEnabled());
    }
}

void PluginPresentationTest::custom_palette_roles_and_corners() {
    PluginPresentation presentation;
    QWidget view;
    QVBoxLayout layout(&view);
    QLabel label("Secondary");
    label.setProperty("muted", true);
    layout.addWidget(&label);
    QLineEdit input;
    layout.addWidget(&input);
    presentation.apply_region("library", &view);
    view.show();
    label.ensurePolished();
    const auto original = label.palette().color(QPalette::WindowText);
    QJsonObject palette{{"background", "#ffffff"}, {"surface", "#f0f0f0"},    {"text", "#161616"},
                        {"accent", "#333366"},     {"accentText", "#ffffff"}, {"mutedText", "#515151"},
                        {"outline", "#636363"},    {"focus", "#663366"}};
    QJsonObject theme{{"palette", palette}, {"corners", QJsonObject{{"controls", 0}, {"cards", 12}}}};
    QVERIFY(presentation.publish("a", "ui.themes.publish", {{"theme", theme}}).contains("result"));
    presentation.choose_theme("a");
    QTRY_COMPARE(label.palette().color(QPalette::WindowText), QColor("#515151"));
    QCOMPARE(input.palette().color(QPalette::Text), QColor("#161616"));
    for (const auto *role : {"mutedText", "outline", "focus"}) {
        auto invalid = palette;
        invalid[role] = "#eeeeee";
        const auto failure =
            presentation
                .publish("a", "ui.validate", {{"changes", QJsonObject{{"theme", QJsonObject{{"palette", invalid}}}}}})
                .value("error")
                .toObject();
        QCOMPARE(failure.value("path").toString(), QStringLiteral("theme.palette.") + role);
        QCOMPARE(label.palette().color(QPalette::WindowText), QColor("#515151"));
    }
    for (const auto &bad : QJsonArray{-1, 13, 1.1, "4px", false, QJsonValue::Null}) {
        theme["corners"] = QJsonObject{{"controls", bad}};
        QVERIFY(presentation.publish("a", "ui.themes.publish", {{"theme", theme}}).contains("error"));
    }
    presentation.remove("a");
    QTRY_COMPARE(label.palette().color(QPalette::WindowText), original);
}

void PluginPresentationTest::layout_preserves_host_items_and_restores_defaults() {
    PluginPresentation presentation;
    QWidget view;
    auto *layout = new QVBoxLayout(&view);
    layout->setSpacing(6);
    auto *header = new QHBoxLayout;
    header->addWidget(new QLabel("Header"));
    auto *trusted = new QPushButton("Trusted");
    auto *results = new QLabel("Results");
    layout->addLayout(header);
    layout->addWidget(trusted);
    layout->addWidget(results, 2);
    results->hide();
    presentation.apply_region("my_files", &view, {{"toolbar", layout->itemAt(0)}, {"entries", layout->itemAt(2)}});

    QJsonObject description{{"spacing", 13}, {"order", QJsonArray{"entries", "toolbar"}}};
    QVERIFY(
        presentation.publish("example", "ui.regions.publishLayout", {{"region", "my_files"}, {"layout", description}})
            .contains("result"));
    presentation.choose_region("my_files", "example");
    QCOMPARE(layout->itemAt(0)->widget(), results);
    QCOMPARE(layout->itemAt(1)->widget(), trusted);
    QCOMPARE(layout->itemAt(2)->layout(), header);
    QCOMPARE(header->parent(), layout);
    QCOMPARE(layout->stretch(0), 2);
    QCOMPARE(layout->spacing(), 13);
    QVERIFY(results->isHidden());

    description["order"] = QJsonArray{"entries"};
    QVERIFY(
        presentation.publish("example", "ui.regions.publishLayout", {{"region", "my_files"}, {"layout", description}})
            .contains("error"));
    QCOMPARE(layout->itemAt(0)->widget(), results);

    presentation.remove("example");
    QCOMPARE(layout->itemAt(0)->layout(), header);
    QCOMPARE(header->parent(), layout);
    QCOMPARE(layout->itemAt(1)->widget(), trusted);
    QCOMPARE(layout->itemAt(2)->widget(), results);
    QCOMPARE(layout->stretch(2), 2);
    QCOMPARE(layout->spacing(), 6);

    QWidget sidebar;
    auto *links = new QVBoxLayout(&sidebar);
    QList<PluginPresentation::RegionSlot> items;
    for (const auto *id : {"library", "running", "files", "workspaces"}) {
        links->addWidget(new QPushButton(id));
        items.append({id, links->itemAt(links->count() - 1)});
    }
    presentation.apply_region("navigation", &sidebar, items);
    const QJsonArray original_slots{"files", "scenarios", "running", "favorites", "workspaces", "library"};
    QVERIFY(presentation
                .publish("example", "ui.regions.publishLayout",
                         {{"region", "navigation"}, {"layout", QJsonObject{{"order", original_slots}}}})
                .contains("result"));
    presentation.choose_region("navigation", "example");
    QCOMPARE(links->itemAt(0), items[2].item);
    QCOMPARE(links->itemAt(3), items[0].item);
    presentation.remove("example");
    for (int i = 0; i < items.size(); ++i)
        QCOMPARE(links->itemAt(i), items[i].item);
}

void PluginPresentationTest::theme_excludes_protected_controls_and_child_windows() {
    PluginPresentation presentation;
    QWidget view;
    QVBoxLayout layout(&view);
    auto *normal = new QLabel("Ordinary");
    auto *protected_widget = new QPushButton("Plugins");
    protected_widget->setProperty("foradeckPluginProtected", true);
    auto *credential = new QLineEdit;
    credential->setEchoMode(QLineEdit::Password);
    layout.addWidget(normal);
    layout.addWidget(protected_widget);
    layout.addWidget(credential);
    QDialog consent(&view);
    QLabel consent_label("Consent", &consent);
    presentation.apply_region("library", &view);
    const QColor original = protected_widget->palette().color(QPalette::WindowText);
    const QColor normal_color = normal->palette().color(QPalette::WindowText);
    const QColor credential_color = credential->palette().color(QPalette::Text);
    const QColor consent_color = consent_label.palette().color(QPalette::WindowText);
    const auto protected_font = protected_widget->font();
    const QJsonObject palette{{"background", "#ffffff"},
                              {"surface", "#eeeeee"},
                              {"text", "#202020"},
                              {"accent", "#201d81"},
                              {"accentText", "#ffffff"}};
    const QJsonObject theme{{"palette", palette}, {"font", QJsonObject{{"size", 20}}}};
    QVERIFY(presentation.publish("example", "ui.themes.publish", {{"theme", theme}}).contains("result"));
    presentation.choose_theme("example");
    view.ensurePolished();
    QCOMPARE(normal->palette().color(QPalette::WindowText), QColor("#202020"));
    QCOMPARE(protected_widget->palette().color(QPalette::WindowText), original);
    QCOMPARE(protected_widget->font(), protected_font);
    QCOMPARE(credential->palette().color(QPalette::Text), QColor("#202020"));
    QCOMPARE(consent_label.palette().color(QPalette::WindowText), consent_color);
    auto *dynamic_label = new QLabel("Dynamic", &view);
    dynamic_label->ensurePolished();
    QCOMPARE(dynamic_label->palette().color(QPalette::WindowText), QColor("#202020"));
    presentation.remove("example");
    QCOMPARE(normal->palette().color(QPalette::WindowText), normal_color);
    QCOMPARE(credential->palette().color(QPalette::Text), credential_color);
}

void PluginPresentationTest::red_palette_themes_header_and_secondary_text_then_restores() {
    PluginPresentation presentation;
    QFrame shell;
    QVBoxLayout shell_layout(&shell);
    auto *center = new QFrame;
    center->setObjectName("library_workspace");
    shell_layout.addWidget(center);
    QVBoxLayout content(center);
    auto *view = new QWidget;
    content.addWidget(view);
    QVBoxLayout layout(view);
    auto *table = new QTreeWidget;
    table->setHeaderLabels({"Name"});
    layout.addWidget(table);
    auto *secondary = new QLabel("Not running");
    secondary->setProperty("muted", true);
    layout.addWidget(secondary);
    shell.setStyleSheet("QFrame#library_workspace { background-color: #22252b; }"
                        "QHeaderView::section { background-color: #22252b; }"
                        "QLabel[muted=\"true\"] { color: #888888; }");
    presentation.apply_region("shell", &shell);
    presentation.apply_region("library", view);
    shell.resize(380, 200);
    shell.show();
    const auto header_color = [table] { return table->header()->viewport()->grab().toImage().pixelColor(2, 3); };
    const auto base_header = header_color();
    const auto base_center = center->palette().color(QPalette::Window);
    const auto base_text = secondary->palette().color(QPalette::WindowText);
    const QJsonObject palette{{"background", "#ff0000"},
                              {"surface", "#ff0000"},
                              {"text", "#000000"},
                              {"accent", "#ffffff"},
                              {"accentText", "#000000"}};
    QVERIFY(presentation.publish("red", "ui.themes.publish", {{"theme", QJsonObject{{"palette", palette}}}})
                .contains("result"));
    presentation.choose_theme("red");
    QTRY_COMPARE(header_color(), QColor("#ff0000"));
    QCOMPARE(center->palette().color(QPalette::Window), QColor("#ff0000"));
    QCOMPARE(secondary->palette().color(QPalette::WindowText), QColor("#000000"));
    presentation.remove("red");
    QTRY_COMPARE(header_color(), base_header);
    QCOMPARE(center->palette().color(QPalette::Window), base_center);
    QCOMPARE(secondary->palette().color(QPalette::WindowText), base_text);
}

void PluginPresentationTest::red_palette_themes_library_chrome_data() {
    QTest::addColumn<QString>("scheme");
    QTest::newRow("dark") << QStringLiteral("dark");
    QTest::newRow("light") << QStringLiteral("light");
}

void PluginPresentationTest::red_palette_themes_library_chrome() {
    QFETCH(QString, scheme);
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    const auto database_path = profile.filePath("foradeck.db");
    {
        Database database(database_path);
        app_record record;
        record.name = "Demo entry";
        record.path = QCoreApplication::applicationFilePath();
        database.save_application(record);
    }
    DesktopService service(nullptr, profile.path(), database_path);
    service.settings.setValue("appearance/theme", scheme);
    service.settings.setValue("appearance/animations", false);
    service.settings.setValue("shortcuts/global", "");
    service.settings.setValue("shortcuts/overlay", "");
    service.settings.setValue("files/mode", "selected");
    service.settings.setValue("files/roots", QStringList{profile.path()});
    QSettings approvals(profile.filePath("plugin-authorizations.ini"), QSettings::IniFormat);
    approvals.setValue("appearance/theme", "red");
    approvals.sync();
    service.files->configure(file_search_mode::selected, {profile.path()});
    MainWindow window(service);
    window.resize(1680, 770);
    window.show();

    auto *presentation = service.findChild<PluginPresentation *>();
    auto *shell = window.findChild<QFrame *>("shell");
    auto *workspace = window.findChild<QFrame *>("library_workspace");
    auto *splitter = window.findChild<QSplitter *>("library_splitter");
    auto *segments = window.findChild<QFrame *>("file_search_switch");
    auto *unselected = segments ? segments->findChild<QPushButton *>("search_files") : nullptr;
    auto *selected = segments ? segments->findChild<QPushButton *>("search_applications") : nullptr;
    auto *hint = window.findChild<QLabel *>("search_shortcut_hint");
    auto *list = window.findChild<QTreeView *>("application_list");
    auto *details = window.findChild<QWidget *>("details");
    QVERIFY(presentation && shell && workspace && splitter && segments && unselected && selected && hint && list &&
            details);
    QLabel *footer = nullptr;
    for (auto *label : workspace->findChildren<QLabel *>())
        if (label->property("caption").toBool() && label->text().startsWith(QStringLiteral("↑↓")))
            footer = label;
    QVERIFY(footer && footer->isVisible());
    QTRY_VERIFY(hint->isVisible());
    QTRY_VERIFY(segments->isVisible());

    emit service.updates.up_to_date(true);
    QFrame *notice = nullptr;
    for (auto *frame : window.findChildren<QFrame *>("notification"))
        if (frame->isVisible() && frame->findChild<QLabel *>())
            notice = frame;
    QVERIFY(notice);
    auto *progress = notice->findChild<QProgressBar *>("notification_progress");
    QVERIFY(progress);
    QPropertyAnimation *countdown = nullptr;
    for (auto *animation : window.findChildren<QPropertyAnimation *>())
        if (animation->targetObject() == progress && animation->propertyName() == "value")
            countdown = animation;
    QVERIFY(countdown);
    countdown->stop();
    progress->show();
    progress->setValue(3500);
    QCoreApplication::processEvents();

    const auto sample = [shell](const QImage &image, const QWidget *widget, const QPoint &point) {
        return image.pixelColor((QPointF(widget->mapTo(shell, point)) * image.devicePixelRatio()).toPoint());
    };
    const auto palette_colors = [&] {
        const auto image = shell->grab().toImage();
        // With animations disabled the banner can clip the manually shown bar.
        const auto bar = progress->grab().toImage();
        return QList<QColor>{
            sample(image, splitter->handle(1), {2, 20}),
            sample(image, workspace, {0, 0}),
            sample(image, workspace, {12, 12}),
            sample(image, segments, {-4, segments->height() / 2}),
            sample(image, segments, {segments->width() / 2, 1}),
            sample(image, unselected, {8, unselected->height() / 2}),
            sample(image, selected, {8, selected->height() / 2}),
            sample(image, hint, {4, hint->height() / 2}),
            sample(image, list->viewport(), {4, list->viewport()->height() / 2}),
            sample(image, footer, {footer->width() - 3, footer->height() / 2}),
            sample(image, details, {0, 0}),
            sample(image, notice, {notice->width() / 2, notice->height() / 2}),
            bar.pixelColor(bar.width() / 4, bar.height() / 2),
        };
    };
    const auto original = palette_colors();
    QCOMPARE(original.last(), QColor("#F16647"));
    const QColor background("#ff0000");
    const QColor surface("#ff4949");
    const QColor accent("#ffffff");
    const QJsonObject palette{{"background", background.name()},
                              {"surface", surface.name()},
                              {"text", "#000000"},
                              {"accent", accent.name()},
                              {"accentText", "#000000"}};
    QVERIFY(presentation->publish("red", "ui.themes.publish", {{"theme", QJsonObject{{"palette", palette}}}})
                .contains("result"));
    presentation->choose_theme("red");
    const QList<QColor> expected{background, background, surface, surface,    background, background, accent,
                                 background, surface,    surface, background, background, accent};
    progress->show();
    QCoreApplication::processEvents();
    QCOMPARE(palette_colors(), expected);

    QLabel *message_label = nullptr;
    for (auto *label : notice->findChildren<QLabel *>())
        if (label->textFormat() == Qt::RichText)
            message_label = label;
    QVERIFY(message_label);
    QTextDocument message;
    message.setHtml(message_label->text());
    const auto description = message.find("Current version:");
    QVERIFY(!description.isNull());
    QCOMPARE(description.charFormat().foreground().color(), QColor("#000000"));

    presentation->remove("red");
    progress->show();
    QCoreApplication::processEvents();
    QCOMPARE(palette_colors(), original);
}

void PluginPresentationTest::red_palette_themes_hover_and_dialog_contents() {
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    const QDir root(profile.path());
    QVERIFY(root.mkpath("addons/sample"));
    {
        QFile manifest(root.filePath("addons/sample/manifest.json"));
        QFile script(root.filePath("addons/sample/main.js"));
        const QByteArray json =
            R"({"id":"example.sample","name":"Sample","version":"1.0.0","api_version":1,"kind":"js"})";
        const QByteArray code = "void 0;";
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        QCOMPARE(manifest.write(json), json.size());
        QVERIFY(script.open(QIODevice::WriteOnly));
        QCOMPARE(script.write(code), code.size());
    }
    const auto database_path = profile.filePath("foradeck.db");
    {
        Database database(database_path);
        app_record record;
        record.name = "Demo entry";
        record.path = QCoreApplication::applicationFilePath();
        record.favorite = true;
        record.tags = {"example", "second"};
        database.save_application(record);
        workspace_record workspace;
        workspace.name = "Demo workspace";
        workspace_item resource;
        resource.kind = workspace_item_kind::url;
        resource.target = "https://example.invalid/";
        workspace.items.append(resource);
        database.save_workspace(workspace);
    }
    DesktopService service(nullptr, profile.path(), database_path);
    service.settings.setValue("appearance/theme", "dark");
    service.settings.setValue("appearance/animations", false);
    service.settings.setValue("shortcuts/global", "");
    service.settings.setValue("shortcuts/overlay", "");
    QSettings approvals(profile.filePath("plugin-authorizations.ini"), QSettings::IniFormat);
    approvals.setValue("appearance/theme", "red");
    approvals.sync();
    MainWindow window(service);
    window.resize(1680, 770);
    window.show();
    auto *presentation = service.findChild<PluginPresentation *>();
    auto *list = window.findChild<QTreeView *>("application_list");
    QVERIFY(presentation && list);
    QTRY_COMPARE(list->model()->rowCount(), 1);
    const QJsonObject palette{{"background", "#ff0000"},
                              {"surface", "#ff4949"},
                              {"text", "#000000"},
                              {"accent", "#ffffff"},
                              {"accentText", "#000000"}};
    const QJsonObject popup_palette{{"background", "#ff3434"},
                                    {"surface", "#ff5050"},
                                    {"text", "#000000"},
                                    {"accent", "#ffffff"},
                                    {"accentText", "#000000"}};
    const QJsonObject surfaces{{"popups", QJsonObject{{"palette", popup_palette}}}};
    const QJsonObject theme{{"palette", palette}, {"surfaces", surfaces}};
    QVERIFY(presentation->publish("red", "ui.themes.publish", {{"theme", theme}}).contains("result"));
    presentation->choose_theme("red");

    const auto index = list->model()->index(0, 0);
    QStyleOptionViewItem option;
    option.initFrom(list);
    option.rect = {0, 0, 250, 48};
    option.widget = list;
    option.state = QStyle::State_Enabled | QStyle::State_MouseOver;
    QImage row(option.rect.size(), QImage::Format_RGB32);
    row.fill(QColor("#ff4949"));
    {
        QPainter painter(&row);
        list->itemDelegate()->paint(&painter, option, index);
    }
    QCOMPARE(row.pixelColor(220, 24), QColor("#ff0000"));
    QCOMPARE(row.pixelColor(20, 24), QColor("#ffffff"));

    auto *edit = window.findChild<QAction *>("edit_application");
    auto *remove = window.findChild<QAction *>("remove_application");
    auto *settings_action = window.findChild<QAction *>("settings");
    QVERIFY(edit && remove && settings_action);
    list->setCurrentIndex(index);
    QTRY_VERIFY(edit->isEnabled());
    const auto sample = [](QWidget &root, const QWidget &widget, const QPoint &point) {
        const auto image = root.grab().toImage();
        return image.pixelColor((QPointF(widget.mapTo(&root, point)) * image.devicePixelRatio()).toPoint());
    };
    auto *path = window.findChild<QTextEdit *>("inspector_application_path");
    QVERIFY(path && path->isVisible());
    path->setFocus();
    QTRY_VERIFY(path->hasFocus());
    QCOMPARE(sample(*path, *path, {path->width() / 2, 0}), QColor("#ffffff"));

    edit->trigger();
    auto *editor = window.findChild<QDialog *>("application_editor");
    QVERIFY(editor);
    auto *form = editor->findChild<QScrollArea *>();
    auto *tabs = editor->findChild<QTabBar *>("application_options_tabs");
    QVERIFY(form && tabs);
    for (auto *button : editor->findChildren<QPushButton *>())
        if (button->property("disclosure").toBool())
            button->setChecked(true);
    QCoreApplication::processEvents();
    const auto editor_form_color = sample(*editor, *form->widget(), {1, 1});
    QTRY_VERIFY(tabs->isVisible());
    const auto tab = tabs->tabRect(tabs->currentIndex());
    const auto tab_image = tabs->grab().toImage();
    const auto editor_tab_color =
        tab_image.pixelColor((QPointF(tab.left() + 4, tab.center().y()) * tab_image.devicePixelRatio()).toPoint());
    tabs->setCurrentIndex(1);
    auto *aliases = editor->findChild<QPlainTextEdit *>("application_aliases");
    QVERIFY(aliases && aliases->isVisible());
    QCOMPARE(aliases->palette().color(QPalette::Base), QColor("#ff5050"));
    aliases->setFocus();
    QTRY_VERIFY(aliases->hasFocus());
    QCOMPARE(sample(*aliases, *aliases, {aliases->width() / 2, 0}), QColor("#ffffff"));
    editor->reject();

    settings_action->trigger();
    auto *settings = window.findChild<QDialog *>("settings");
    QVERIFY(settings);
    auto *categories = settings->findChild<QWidget *>("settings_categories");
    auto *surface = settings->findChild<QFrame *>("settings_surface");
    QVERIFY(categories && surface);
    auto *pages = surface->findChild<QStackedWidget *>();
    QVERIFY(pages);
    auto *page = qobject_cast<QScrollArea *>(pages->currentWidget());
    QVERIFY(page);
    const auto categories_color = sample(*settings, *categories, {categories->width() / 2, categories->height() - 10});
    const auto settings_page_color = sample(*settings, *page->widget(), {2, 1});
    const QList<QColor> actual{editor_form_color, editor_tab_color, categories_color, settings_page_color};
    const QList<QColor> expected{QColor("#ff5050"), QColor("#ffffff"), QColor("#ff5050"), QColor("#ff5050")};
    QCOMPARE(actual, expected);

    for (const auto *name :
         {"settings_general_category", "settings_appearance_category", "settings_library_category"}) {
        auto *category = settings->findChild<QPushButton *>(name);
        QVERIFY(category);
        category->click();
        const auto boxes = pages->currentWidget()->findChildren<QCheckBox *>();
        QVERIFY(!boxes.isEmpty());
        for (auto *box : boxes) {
            if (!box->isEnabled())
                continue;
            box->setChecked(true);
            QStyleOptionButton option;
            option.initFrom(box);
            const auto indicator = box->style()->subElementRect(QStyle::SE_CheckBoxIndicator, &option, box);
            QCOMPARE(sample(*box, *box, {indicator.left(), indicator.center().y()}), QColor("#ffffff"));
        }
    }

    auto *profile_category = settings->findChild<QPushButton *>("settings_profile_category");
    auto *update_category = settings->findChild<QPushButton *>("settings_update_category");
    QVERIFY(profile_category && update_category);
    profile_category->click();
    auto *diagnostics = pages->currentWidget()->findChild<QPlainTextEdit *>();
    QVERIFY(diagnostics);
    QCOMPARE(diagnostics->palette().color(QPalette::Base), QColor("#ff3434"));
    update_category->click();
    auto *channel = pages->currentWidget()->findChild<QComboBox *>();
    auto *token = pages->currentWidget()->findChild<QLineEdit *>();
    auto *save_token = pages->currentWidget()->findChild<QPushButton *>("save_github_token");
    auto *delete_token = pages->currentWidget()->findChild<QPushButton *>("delete_github_token");
    QVERIFY(channel && token && save_token && delete_token);
    const auto button_border = [&sample](QPushButton &button) {
        return sample(button, button, {button.width() / 2, 0});
    };
    QVERIFY(!save_token->isEnabled());
    QVERIFY(!delete_token->isEnabled());
    QCOMPARE(button_border(*save_token), QColor("#b33838"));
    QCOMPARE(button_border(*delete_token), QColor("#b33838"));
    QCOMPARE(channel->palette().color(QPalette::Button), QColor("#ff5050"));
    QCOMPARE(token->echoMode(), QLineEdit::Password);
    QCOMPARE(token->palette().color(QPalette::Base), QColor("#ff5050"));
    QCOMPARE(token->palette().color(QPalette::PlaceholderText), QColor("#000000"));
    token->setFocus();
    QTRY_VERIFY(token->hasFocus());
    QCOMPARE(sample(*token, *token, {token->width() / 2, 0}), QColor("#ffffff"));
    token->setText("sample_token");
    QVERIFY(save_token->isEnabled());
    QVERIFY(!delete_token->isEnabled());
    QCOMPARE(button_border(*save_token), QColor("#732424"));
    QCOMPARE(token->displayText().size(), token->text().size());
    QVERIFY(token->displayText() != token->text());
    emit service.updates.download_progress(50, 100);
    auto *progress = pages->currentWidget()->findChild<QProgressBar *>("update_progress");
    QVERIFY(progress && progress->isVisible());
    QCOMPARE(sample(*progress, *progress, {progress->width() / 4, progress->height() / 2}), QColor("#ffffff"));
    QVERIFY(sample(*progress, *progress, {progress->width() * 3 / 4, progress->height() / 2}) != QColor("#ffffff"));
    auto *help = settings->findChild<QAbstractButton *>("settings_help_category");
    QVERIFY(help);
    help->click();
    auto *tour_button = pages->currentWidget()->findChild<QPushButton *>();
    QVERIFY(tour_button);
    tour_button->click();
    auto *tour = settings->findChild<QDialog *>("tutorial");
    QVERIFY(tour);
    auto *tour_surface = tour->findChild<QFrame *>("tutorial_surface");
    auto *tour_progress = tour->findChild<QProgressBar *>("tutorial_progress");
    QVERIFY(tour_surface && tour_progress);
    QTRY_COMPARE(sample(*tour, *tour_surface, {0, 0}), QColor("#ff3434"));
    QCOMPARE(sample(*tour, *tour_surface, {12, 12}), QColor("#ff5050"));
    QCOMPARE(sample(*tour, *tour_progress, {10, 4}), QColor("#ffffff"));
    tour->reject();
    settings->close();

    service.navigate("workspaces");
    auto *workspaces = window.findChild<QWidget *>("workspaces");
    QVERIFY(workspaces);
    auto *workspace_list = workspaces->findChild<QTreeWidget *>();
    QTRY_VERIFY(workspace_list && workspace_list->isVisible() && workspace_list->topLevelItemCount() == 1);
    workspace_list->setCurrentItem(workspace_list->topLevelItem(0));
    QCoreApplication::processEvents();
    const auto row_area = workspace_list->visualItemRect(workspace_list->topLevelItem(0));
    const int join = workspace_list->header()->sectionViewportPosition(1);
    QCOMPARE(sample(*workspace_list->viewport(), *workspace_list->viewport(), {join, row_area.center().y()}),
             QColor("#ffffff"));
    QCOMPARE(sample(*workspace_list->viewport(), *workspace_list->viewport(), {join + 2, row_area.top() + 2}),
             QColor("#ffffff"));
    QVERIFY(sample(*workspace_list->viewport(), *workspace_list->viewport(), {2, row_area.top()}) != QColor("#ffffff"));

    service.navigate("plugins");
    auto *plugin_list = window.findChild<QListWidget *>("plugin_list");
    QTRY_VERIFY(plugin_list && plugin_list->isVisible());
    QCoreApplication::processEvents();
    auto *plugin_details = window.findChild<QScrollArea *>("plugin_details");
    QVERIFY(plugin_details && plugin_details->isVisible());
    QCOMPARE(sample(window, *plugin_list, plugin_list->rect().center()), QColor("#ff0000"));
    QCOMPARE(sample(window, *plugin_details, plugin_details->rect().center()), QColor("#ff0000"));
    QCOMPARE(sample(window, *plugin_list, {0, 0}), QColor("#ff4949"));
    QCOMPARE(sample(window, *plugin_details, {0, 0}), QColor("#ff4949"));
    QCOMPARE(sample(window, *plugin_list, {plugin_list->width() / 2, 0}), QColor("#b33333"));
    QCOMPARE(sample(window, *plugin_details, {plugin_details->width() / 2, 0}), QColor("#b33333"));

    service.navigate("library");
    QTRY_COMPARE(list->model()->rowCount(), 1);
    list->setCurrentIndex(list->model()->index(0, 0));
    auto *tags_action = window.findChild<QAction *>("bulk_edit");
    QTRY_VERIFY(tags_action && tags_action->isEnabled());
    tags_action->trigger();
    auto *tag_dialog = window.findChild<QDialog *>("application_tags_dialog");
    QVERIFY(tag_dialog);
    auto *tags = tag_dialog->findChild<QListWidget *>();
    QVERIFY(tags && tags->count() >= 2);
    tags->setCurrentRow(0);
    const auto tag_rect = tags->visualItemRect(tags->item(0));
    const QPoint tag_center(tag_rect.right() - 12, tag_rect.center().y());
    QCOMPARE(sample(*tags->viewport(), *tags->viewport(), tag_center), QColor("#ffffff"));
    QVERIFY(sample(*tags->viewport(), *tags->viewport(), tag_rect.topLeft()) != QColor("#ffffff"));
    tag_dialog->reject();
    QTRY_VERIFY(remove->isEnabled());

    QColor confirmation_background;
    QColor confirmation_caption;
    QTimer::singleShot(0, &window, [&] {
        auto *modal = QApplication::activeModalWidget();
        if (auto *confirmation = qobject_cast<QMessageBox *>(modal)) {
            confirmation_background =
                sample(*confirmation, *confirmation, {confirmation->width() / 2, confirmation->height() - 3});
            confirmation_caption = confirmation->property("foradeckPluginCaptionColor").value<QColor>();
            confirmation->button(QMessageBox::Cancel)->click();
        } else if (modal) {
            modal->close();
        }
    });
    remove->trigger();
    QCOMPARE(confirmation_background, QColor("#ff3434"));
    QCOMPARE(confirmation_caption, QColor("#ff3434"));
    QCOMPARE(list->model()->rowCount(), 1);
}

void PluginPresentationTest::theme_colors_navigation_marker_and_favorite_stars() {
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    const auto database_path = profile.filePath("foradeck.db");
    {
        Database database(database_path);
        app_record record;
        record.name = "Favorite entry";
        record.path = QCoreApplication::applicationFilePath();
        record.favorite = true;
        database.save_application(record);
    }
    DesktopService service(nullptr, profile.path(), database_path);
    service.settings.setValue("appearance/theme", "dark");
    service.settings.setValue("appearance/animations", false);
    MainWindow window(service);
    window.show();
    auto *presentation = service.findChild<PluginPresentation *>();
    auto *list = window.findChild<QTreeView *>("application_list");
    auto *cards = window.findChild<QListView *>("application_cards");
    auto *favorite = window.findChild<QPushButton *>("inspector_favorite");
    QPushButton *navigation = nullptr;
    for (auto *button : window.findChildren<QPushButton *>())
        if (button->property("navigation_section").toString() == "library")
            navigation = button;
    QVERIFY(presentation && list && cards && favorite && navigation && navigation->isChecked());
    QTRY_COMPARE(list->model()->rowCount(), 1);
    QTRY_VERIFY(favorite->isEnabled());
    const auto marker_color = [navigation] {
        const auto image = navigation->grab().toImage();
        return image.pixelColor(qRound(3 * image.devicePixelRatio()), image.height() / 2);
    };
    const auto icon_color = [favorite] {
        const auto image = favorite->icon().pixmap(QSize(24, 24)).toImage();
        return image.pixelColor(image.width() / 2, image.height() / 2);
    };
    const auto delegate_star = [](QAbstractItemView *view, const QSize &size, const QPoint &point) {
        QStyleOptionViewItem option;
        option.initFrom(view);
        option.rect = QRect(QPoint(), size);
        option.font.setPixelSize(14);
        option.widget = view;
        option.state = QStyle::State_Enabled;
        QImage image(size, QImage::Format_RGB32);
        image.fill(Qt::black);
        QPainter painter(&image);
        view->itemDelegate()->paint(&painter, option, view->model()->index(0, 0));
        return image.pixelColor(point);
    };
    const auto original_marker = marker_color();
    const auto original_star = icon_color();
    const QColor marker("#15483f");
    const QColor star("#f3cb86");
    QJsonObject palette{{"background", "#101b22"}, {"surface", "#182b32"},    {"text", "#dbe9e8"},
                        {"accent", "#73dfc6"},     {"accentText", "#10302a"}, {"selectionMarker", marker.name()},
                        {"favorite", star.name()}};
    const auto publish = [&](const QJsonObject &colors) {
        return presentation->publish("custom", "ui.themes.publish", {{"theme", QJsonObject{{"palette", colors}}}});
    };
    QVERIFY(publish(palette).contains("result"));
    presentation->choose_theme("custom");
    QCOMPARE(marker_color(), marker);
    QCOMPARE(icon_color(), star);
    QCOMPARE(delegate_star(list, {250, 48}, {20, 24}), star);
    QCOMPARE(delegate_star(cards, {240, 184}, {187, 28}), star);
    const auto unpainted = delegate_star(cards, {240, 184}, {4, 4});
    QJsonObject square{{"palette", palette}, {"corners", QJsonObject{{"cards", 0}}}};
    QVERIFY(presentation->publish("custom", "ui.themes.publish", {{"theme", square}}).contains("result"));
    QVERIFY(delegate_star(cards, {240, 184}, {4, 4}) != unpainted);

    palette.insert("selectionMarker", "#73dfc6");
    QVERIFY(publish(palette).contains("error"));
    QCOMPARE(marker_color(), marker);
    palette.insert("selectionMarker", marker.name());
    palette.insert("favorite", "#182b32");
    QVERIFY(publish(palette).contains("error"));
    QCOMPARE(icon_color(), star);

    presentation->remove("custom");
    QCOMPARE(marker_color(), original_marker);
    QCOMPARE(icon_color(), original_star);
}

void PluginPresentationTest::plugin_search_icon_tracks_theme_changes() {
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
    service.settings.setValue("appearance/theme", "dark");
    MainWindow window(service);
    auto *search = window.findChild<QLineEdit *>("plugin_search");
    QVERIFY(search && !search->actions().isEmpty());
    const auto icon = [search] { return search->actions().first()->icon().pixmap(20, 20).toImage(); };
    const auto dark = icon();
    service.settings.setValue("appearance/theme", "light");
    emit service.appearance_changed();
    QVERIFY(icon() != dark);
    QCOMPARE(icon(), appearance::icon("search").pixmap(20, 20).toImage());
    service.settings.setValue("appearance/theme", "dark");
    emit service.appearance_changed();
    QCOMPARE(icon(), dark);
}

void PluginPresentationTest::selected_plugin_row_keeps_contrast_and_rounded_focus() {
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
    MainWindow window(service);
    auto *list = window.findChild<QListWidget *>("plugin_list");
    QVERIFY(list);
    auto *item = new QListWidgetItem(list);
    appearance::set_icon_theme({{"colors", QJsonObject{{"plugin", "#005500"}}}});
    const auto restore = qScopeGuard([] { appearance::set_icon_theme({}); });
    QStyleOptionViewItem option;
    option.initFrom(list);
    option.state |= QStyle::State_Selected | QStyle::State_HasFocus;
    option.rect = QRect(0, 0, 240, 64);
    option.palette.setColor(QPalette::Highlight, QColor("#005500"));
    option.palette.setColor(QPalette::HighlightedText, Qt::white);
    option.palette.setColor(QPalette::Link, Qt::white);
    for (const auto *name : {"plugin", "palette"}) {
        item->setData(Qt::UserRole + 1, name);
        QImage image(option.rect.size(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::black);
        QPainter painter(&image);
        list->itemDelegate()->paint(&painter, option, list->model()->index(0, 0));
        painter.end();
        int brightest = 0;
        for (int y = 8; y < 56; ++y)
            for (int x = 14; x < 14 + option.fontMetrics.height() + 4; ++x)
                brightest = qMax(brightest, image.pixelColor(x, y).red());
        QVERIFY(brightest > 200);
        // The outer arc should contain only the focus color over the black background.
        const auto corner = image.pixelColor(4, 4);
        QCOMPARE(corner.green(), corner.red());
    }
}

void PluginPresentationTest::theme_colors_icons_and_replaces_branding() {
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
    service.settings.setValue("appearance/animations", false);
    QSettings approvals(profile.filePath("plugin-authorizations.ini"), QSettings::IniFormat);
    approvals.setValue("appearance/theme", "custom");
    approvals.sync();
    MainWindow window(service);
    window.show();
    auto *presentation = service.findChild<PluginPresentation *>();
    QPushButton *navigation = nullptr;
    QPushButton *files = nullptr;
    for (auto *button : window.findChildren<QPushButton *>()) {
        if (button->property("navigation_section").toString() == "library")
            navigation = button;
        if (button->property("navigation_section").toString() == "files")
            files = button;
    }
    auto *tray = window.findChild<QSystemTrayIcon *>();
    auto *wordmark = window.findChild<QLabel *>("brand_wordmark");
    auto *mark = window.findChild<QLabel *>("brand_mark");
    auto *settings_action = window.findChild<QAction *>("settings");
    const auto publish = [&](const QJsonObject &theme) {
        return presentation->publish("custom", "ui.themes.publish", {{"theme", theme}});
    };
    const QJsonObject icons{
        {"color", "#e0a020"}, {"selectedColor", "#ab127d"}, {"colors", QJsonObject{{"settings", "#3276de"}}}};
    const QJsonObject branding{{"mark", "forasource"}, {"color", "#209040"}, {"wordmarkDotColor", "#caf012"}};
    QVERIFY(navigation && files && tray && wordmark && mark && settings_action);
    const auto original_icon = window.windowIcon().pixmap(32, 32).toImage();
    const auto original_button = navigation->grab().toImage();
    const auto contains_color = [](const QImage &image, const QColor &color) {
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                if (image.pixelColor(x, y) == color)
                    return true;
        return false;
    };
    QVERIFY(publish({{"icons", icons}, {"branding", branding}}).contains("result"));
    const auto themed_icon = window.windowIcon().pixmap(32, 32).toImage();
    QVERIFY(contains_color(themed_icon, QColor("#209040")));
    QCOMPARE(tray->icon().pixmap(32, 32).toImage(), themed_icon);
    QCOMPARE(mark->pixmap().toImage(), window.windowIcon().pixmap(mark->size()).toImage());
    QVERIFY(wordmark->text().contains("#caf012"));
    QVERIFY(contains_color(navigation->grab().toImage(), QColor("#ab127d")));
    QVERIFY(contains_color(files->grab().toImage(), QColor("#e0a020")));
    QVERIFY(contains_color(settings_action->icon().pixmap(32, 32).toImage(), QColor("#3276de")));
    const QJsonObject invalid_branding{{"mark", "../mark.svg"}};
    QVERIFY(publish({{"branding", invalid_branding}}).contains("error"));
    QCOMPARE(window.windowIcon().pixmap(32, 32).toImage(), themed_icon);
    auto other_mark = branding;
    other_mark.insert("mark", "fora-deck");
    QVERIFY(publish({{"icons", icons}, {"branding", other_mark}}).contains("result"));
    const auto other_icon = window.windowIcon().pixmap(32, 32).toImage();
    QVERIFY(contains_color(other_icon, QColor("#209040")));
    QVERIFY(other_icon != themed_icon);
    presentation->remove("custom");
    QCOMPARE(window.windowIcon().pixmap(32, 32).toImage(), original_icon);
    QCOMPARE(navigation->grab().toImage(), original_button);
}

void PluginPresentationTest::theme_colors_drop_zone_and_prompt_in_both_add_dialogs() {
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
    service.settings.setValue("appearance/theme", "dark");
    service.settings.setValue("appearance/animations", false);
    MainWindow window(service);
    window.show();
    auto *presentation = service.findChild<PluginPresentation *>();
    auto *add = window.findChild<QAction *>("add_items");
    QVERIFY(presentation && add);
    QTRY_VERIFY(add->isEnabled());
    const QJsonObject palette{{"background", "#ff3434"},
                              {"surface", "#ff5050"},
                              {"text", "#000000"},
                              {"accent", "#ffffff"},
                              {"accentText", "#10302a"}};
    const QJsonObject surfaces{{"popups", QJsonObject{{"palette", palette}}}};
    QVERIFY(presentation->publish("custom", "ui.themes.publish", {{"theme", QJsonObject{{"surfaces", surfaces}}}})
                .contains("result"));
    presentation->choose_theme("custom");
    add->trigger();
    auto *dialog = window.findChild<QDialog *>("add_items_dialog");
    QVERIFY(dialog);
    const auto verify_drop_zone = [](QDialog &dialog) {
        auto *zone = dialog.findChild<QWidget *>("file_drop_zone");
        QVERIFY(zone && zone->isVisible());
        auto *caption = zone->findChild<QLabel *>();
        QVERIFY(caption);
        const auto fill = [zone] {
            const auto image = zone->grab().toImage();
            return image.pixelColor((QPointF(15, 15) * image.devicePixelRatio()).toPoint());
        };
        QCOMPARE(fill(), QColor("#ff5050"));
        QCOMPARE(caption->palette().color(caption->foregroundRole()), QColor("#000000"));

        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(QCoreApplication::applicationFilePath())});
        QDragEnterEvent enter({15, 15}, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(zone, &enter);
        QVERIFY(enter.isAccepted());
        QCOMPARE(fill(), QColor("#ffffff"));
        QCOMPARE(caption->palette().color(caption->foregroundRole()), QColor("#10302a"));
        QDragLeaveEvent leave;
        QApplication::sendEvent(zone, &leave);
        QCOMPARE(fill(), QColor("#ff5050"));
        QCOMPARE(caption->palette().color(caption->foregroundRole()), QColor("#000000"));
    };
    verify_drop_zone(*dialog);
    auto *manual = dialog->findChild<QPushButton *>("add_application_manually");
    QVERIFY(manual);
    manual->click();
    auto *editor = window.findChild<QDialog *>("application_editor");
    QVERIFY(editor);
    verify_drop_zone(*editor);
}

void PluginPresentationTest::theme_separates_windows_menus_and_tooltips() {
    PluginPresentation presentation;
    QMainWindow main;
    auto *shell = new QWidget;
    main.setCentralWidget(shell);
    QVBoxLayout layout(shell);
    QPushButton button("Help", shell);
    button.setToolTip("Theme test help");
    layout.addWidget(&button);
    QPushButton protected_button("Protected help", shell);
    protected_button.setProperty("foradeckPluginProtected", true);
    protected_button.setToolTip("Protected test help");
    layout.addWidget(&protected_button);
    QComboBox choices(shell);
    choices.addItems({"One", "Two"});
    layout.addWidget(&choices);
    QDialog dialog(&main);
    QMenu menu(&dialog);
    auto *submenu = menu.addMenu("More");
    submenu->addAction("Entry");
    QInputDialog input_dialog(&main);
    QMessageBox consent(&main);
    consent.setProperty("foradeckPluginProtected", true);
    QFileDialog file_dialog(&main);
    file_dialog.setOption(QFileDialog::DontUseNativeDialog);
    QDialog protected_dialog(&main);
    protected_dialog.setProperty("foradeckPluginProtected", true);
    QMenu protected_menu(&protected_dialog);
    protected_menu.addAction("Protected entry");
    presentation.set_main_window(&main);
    presentation.apply_region("shell", shell);
    main.show();
    dialog.show();
    const auto original_dialog = dialog.styleSheet();
    const auto original_consent = consent.styleSheet();
    const auto colors = [](const QString &background) {
        return QJsonObject{{"background", background},
                           {"surface", background},
                           {"text", "#000000"},
                           {"accent", "#000000"},
                           {"accentText", "#ffffff"}};
    };
    const QJsonObject defaults{{"palette", colors("#eeeeee")}};
    QJsonObject surfaces{{"main", QJsonObject{{"palette", colors("#ffa0a0")}}},
                         {"popups", QJsonObject{{"palette", colors("#ffc0a0")}}},
                         {"menus", QJsonObject{{"palette", colors("#a0ffc0")}}},
                         {"tooltips", QJsonObject{{"palette", colors("#c0d0ff")}}}};
    auto theme = defaults;
    theme.insert("surfaces", surfaces);
    QVERIFY(presentation.publish("example", "ui.themes.publish", {{"theme", theme}}).contains("result"));
    presentation.choose_theme("example");
    const auto center_color = [](QWidget &widget) {
        const auto image = widget.grab().toImage();
        return image.pixelColor(image.width() / 2, image.height() - 3);
    };
    QCOMPARE(center_color(main), QColor("#ffa0a0"));
    QCOMPARE(main.property("foradeckPluginCaptionColor").value<QColor>(), QColor("#ffa0a0"));
    QCOMPARE(center_color(dialog), QColor("#ffc0a0"));
    menu.popup(dialog.mapToGlobal(QPoint(2, 2)));
    QCOMPARE(center_color(menu), QColor("#a0ffc0"));
    submenu->popup(dialog.mapToGlobal(QPoint(2, 2)));
    QCOMPARE(center_color(*submenu), QColor("#a0ffc0"));
    surfaces.insert("menus", QJsonObject{{"palette", colors("#a0d0ff")}});
    theme.insert("surfaces", surfaces);
    QVERIFY(presentation.publish("example", "ui.themes.publish", {{"theme", theme}}).contains("result"));
    QCOMPARE(center_color(*submenu), QColor("#a0d0ff"));
    submenu->hide();
    menu.hide();
    choices.showPopup();
    QCOMPARE(choices.view()->viewport()->palette().color(QPalette::Base), QColor("#a0d0ff"));
    choices.hidePopup();
    input_dialog.show();
    QCOMPARE(center_color(input_dialog), QColor("#ffc0a0"));
    input_dialog.hide();
    consent.show();
    QCOMPARE(consent.styleSheet(), original_consent);
    consent.hide();
    file_dialog.show();
    QVERIFY(file_dialog.styleSheet().isEmpty());
    file_dialog.hide();
    protected_dialog.show();
    protected_menu.popup(protected_dialog.mapToGlobal(QPoint(2, 2)));
    QVERIFY(protected_menu.styleSheet().isEmpty());
    QVERIFY(protected_dialog.styleSheet().isEmpty());
    protected_menu.hide();
    protected_dialog.hide();
    // Let Qt finish changing focus after closing the popup and modal windows.
    QCoreApplication::processEvents();

    QHelpEvent help(QEvent::ToolTip, button.rect().center(), button.mapToGlobal(button.rect().center()));
    QApplication::sendEvent(&button, &help);
    const auto tooltip_color = [&] {
        for (auto *window : QApplication::topLevelWidgets()) {
            if (window->windowType() != Qt::ToolTip || !window->isVisible())
                continue;
            const auto image = window->grab().toImage();
            return image.pixelColor(qRound(3 * image.devicePixelRatio()), image.height() / 2);
        }
        return QColor{};
    };
    QTRY_COMPARE(tooltip_color(), QColor("#c0d0ff"));
    button.setToolTip("Second theme test help");
    QHelpEvent second_help(QEvent::ToolTip, button.rect().center(), button.mapToGlobal(button.rect().center()));
    QApplication::sendEvent(&button, &second_help);
    QCOMPARE(QToolTip::text(), QString("Second theme test help"));
    QTRY_COMPARE(tooltip_color(), QColor("#c0d0ff"));
    QHelpEvent protected_help(QEvent::ToolTip, protected_button.rect().center(),
                              protected_button.mapToGlobal(protected_button.rect().center()));
    QApplication::sendEvent(&protected_button, &protected_help);
    QCOMPARE(QToolTip::text(), QString("Protected test help"));
    QVERIFY(tooltip_color() != QColor("#c0d0ff"));
    for (auto *window : QApplication::topLevelWidgets())
        if (window->windowType() == Qt::ToolTip && window->isVisible())
            QVERIFY(!window->property("foradeckPluginThemeScope").isValid());

    surfaces.insert("unknown", defaults);
    theme.insert("surfaces", surfaces);
    QVERIFY(presentation.publish("example", "ui.themes.publish", {{"theme", theme}}).contains("error"));
    QCOMPARE(center_color(dialog), QColor("#ffc0a0"));
    presentation.remove("example");
    QCOMPARE(dialog.styleSheet(), original_dialog);
    QVERIFY(menu.styleSheet().isEmpty());
    QToolTip::hideText();
}

void PluginPresentationTest::palette_themes_native_control_states() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QSettings settings(directory.filePath("settings.ini"), QSettings::IniFormat);
    settings.setValue("appearance/theme", "dark");
    const auto old_palette = qApp->palette();
    const auto old_style = qApp->styleSheet();
    const auto old_font = qApp->font();
    const auto restore_appearance = qScopeGuard([&] {
        qApp->setStyleSheet(old_style);
        qApp->setPalette(old_palette);
        qApp->setFont(old_font);
    });
    appearance::apply(settings);

    QWidget root;
    QVBoxLayout layout(&root);
    QPushButton primary("Save workspace");
    primary.setProperty("primary", true);
    QProgressBar progress;
    progress.setRange(0, 100);
    progress.setValue(50);
    QListWidget list;
    list.addItem("Example");
    list.setCurrentRow(0);
    QSlider slider(Qt::Horizontal);
    slider.setRange(0, 10);
    slider.setValue(5);
    for (auto *widget : {static_cast<QWidget *>(&primary), static_cast<QWidget *>(&progress),
                         static_cast<QWidget *>(&list), static_cast<QWidget *>(&slider)})
        layout.addWidget(widget);
    root.resize(360, 260);
    root.show();

    const auto pixel = [](QWidget &widget, const QPoint &point) {
        const auto image = widget.grab().toImage();
        return image.pixelColor((QPointF(point) * image.devicePixelRatio()).toPoint());
    };
    const auto button_fill = [&] { return pixel(primary, {14, primary.height() / 2}); };
    const auto row = list.visualItemRect(list.item(0));
    const auto row_fill = [&] { return pixel(*list.viewport(), {row.right() - 15, row.center().y()}); };
    const auto original = button_fill();

    PluginPresentation presentation;
    presentation.apply_region("library", &root);
    const QJsonObject palette{{"background", "#15111d"},
                              {"surface", "#231a2e"},
                              {"text", "#f3ecfa"},
                              {"accent", "#bc94eb"},
                              {"accentText", "#251535"}};
    QVERIFY(presentation.publish("violet", "ui.themes.publish", {{"theme", QJsonObject{{"palette", palette}}}})
                .contains("result"));
    presentation.choose_theme("violet");
    primary.setDown(true);
    const auto pressed = button_fill();
    primary.setDown(false);
    const auto active = button_fill();
    primary.setEnabled(false);
    const auto disabled = button_fill();
    const QList<QColor> actual{active,
                               pressed,
                               disabled,
                               row_fill(),
                               pixel(progress, {progress.width() * 3 / 4, progress.height() / 2}),
                               pixel(slider, {slider.width() / 4, slider.height() / 2})};
    const QList<QColor> expected{QColor("#bc94eb"), QColor("#a984d4"), QColor("#231a2e"),
                                 QColor("#bc94eb"), QColor("#231a2e"), QColor("#231a2e")};
    QCOMPARE(actual, expected);

    const QJsonObject button{{"type", "button"}, {"id", "refresh"}, {"text", "Refresh"}};
    const QJsonObject description{{"title", "Example panel"}, {"elements", QJsonArray{button}}};
    QVERIFY(presentation.publish("example", "ui.panels.publish", {{"panel", description}}).contains("result"));
    auto *panel = presentation.create_panel("example", &root);
    QVERIFY(panel);
    layout.addWidget(panel);
    panel->show();
    auto *panel_button = panel->findChild<QPushButton *>();
    QVERIFY(panel_button);
    const auto panel_fill = [&] { return pixel(*panel_button, {14, panel_button->height() / 2}); };
    QCOMPARE(panel_fill(), QColor("#231a2e"));
    primary.setEnabled(true);
    presentation.choose_theme({});
    QCOMPARE(button_fill(), original);
    QVERIFY(panel_fill() != QColor("#231a2e"));
}

void PluginPresentationTest::rejected_panel_keeps_working_description() {
    PluginPresentation presentation;
    QWidget parent;
    const QJsonObject label{{"type", "label"}, {"text", "<b>Literal text</b>"}};
    const QJsonObject button{{"type", "button"}, {"id", "open"}, {"text", "Open"}};
    const QJsonObject accepted{{"title", "Example"}, {"elements", QJsonArray{label, button}}};
    QVERIFY(presentation.publish("example", "ui.panels.publish", {{"panel", accepted}}).contains("result"));
    QJsonObject invalid = accepted;
    invalid["elements"] = QJsonArray{button, button};
    QVERIFY(presentation.publish("example", "ui.panels.publish", {{"panel", invalid}}).contains("error"));
    auto *panel = presentation.create_panel("example", &parent);
    QVERIFY(panel);
    bool plain_text = false;
    for (const auto *child : panel->findChildren<QLabel *>())
        if (child->text() == "<b>Literal text</b>")
            plain_text = child->textFormat() == Qt::PlainText && child->textInteractionFlags() == Qt::NoTextInteraction;
    QVERIFY(plain_text);

    QSignalSpy interactions(&presentation, &PluginPresentation::interaction);
    auto *control = panel->findChild<QPushButton *>();
    QVERIFY(control);
    control->click();
    QCOMPARE(interactions.size(), 1);
    QCOMPARE(interactions.constFirst().at(0).toString(), "example");
    QCOMPARE(interactions.constFirst().at(1).toJsonObject(), QJsonObject({{"id", "open"}, {"type", "click"}}));
    presentation.remove("example");
    QCOMPARE(presentation.create_panel("example", &parent), nullptr);
    QVERIFY(panel->isHidden());
    control->click();
    QCOMPARE(interactions.size(), 1);
}

QTEST_MAIN(PluginPresentationTest)
#include "plugin_presentation_test.moc"
