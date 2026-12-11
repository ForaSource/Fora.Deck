#include <QCoreApplication>
#include <QObject>
#include <QVariant>

class RemovedUiPluginFixture : public QObject {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "io.github.ForaSource.ForaDeck.UiPlugin/1.0")

public:
    RemovedUiPluginFixture() { QCoreApplication::instance()->setProperty("removed_ui_plugin_loaded", true); }
};

#include "removed_ui_plugin_fixture.moc"
