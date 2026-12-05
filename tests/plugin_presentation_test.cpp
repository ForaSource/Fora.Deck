#include <QDialog>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QVBoxLayout>

#include "PluginPresentation.h"

class PluginPresentationTest final : public QObject {
    Q_OBJECT

private slots:
    void layout_preserves_host_items_and_restores_defaults();
    void theme_excludes_protected_controls_and_child_windows();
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
