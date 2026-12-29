#ifndef FORADECK_SETTINGS_VIEW_H
#define FORADECK_SETTINGS_VIEW_H

#include <functional>
#include <QKeySequence>

#include "UiRegistry.h"

namespace settings_view {
struct platform {
    std::function<bool(const QKeySequence &, QString &)> set_global;
    std::function<bool(const QKeySequence &, QString &)> set_overlay;
    std::function<bool(bool, QString &)> set_autostart;
};

enum class failure { none, shortcut, autostart, write };
struct save_result {
    failure reason = failure::none;
    QString message;
};
save_result save_changes(QSettings &settings, const QVariantMap &changes, const platform &system);
}

void register_settings_views(UiRegistry &registry);

#endif
