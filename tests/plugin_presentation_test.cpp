#include <QDialog>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "PluginPresentation.h"

class PluginPresentationTest final : public QObject {
    Q_OBJECT

private slots:
    void layout_preserves_host_items_and_restores_defaults();
    void theme_excludes_protected_controls_and_child_windows();
    void red_palette_themes_header_and_secondary_text_then_restores();
    void rejected_panel_keeps_working_description();
};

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
    QCOMPARE(credential->palette().color(QPalette::Text), credential_color);
    QCOMPARE(consent_label.palette().color(QPalette::WindowText), consent_color);
    auto *dynamic_label = new QLabel("Dynamic", &view);
    dynamic_label->ensurePolished();
    QCOMPARE(dynamic_label->palette().color(QPalette::WindowText), QColor("#202020"));
    presentation.remove("example");
    QCOMPARE(normal->palette().color(QPalette::WindowText), normal_color);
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
