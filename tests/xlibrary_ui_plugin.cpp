#include "xlibrary_ui_registry.h"

class XLibraryUiPlugin : public QObject, public UiPlugin {
    Q_OBJECT
#ifdef FORADECK_INCOMPATIBLE_PLUGIN_FIXTURE
    Q_PLUGIN_METADATA(IID "org.xlibrary.desktop.UiPlugin/2.0")
#else
    Q_PLUGIN_METADATA(IID XLIBRARY_UI_PLUGIN_IID)
#endif
    Q_INTERFACES(UiPlugin)

public:
    void configure(UiRegistry &registry) override {
        registry.replace("shell", [](const ui_context &, QWidget *parent) {
            auto *widget = new QWidget(parent);
            widget->setProperty("source", "XLibrary UI plugin");
            return widget;
        });
    }
};

#include "xlibrary_ui_plugin.moc"
