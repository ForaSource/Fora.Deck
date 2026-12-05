#include "WindowManager.h"

void WindowManager::update_theme(const QString &preference, const bool system_light) {
    dark_theme = preference == "dark" || (preference == "system" && !system_light);
}
