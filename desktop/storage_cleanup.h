#pragma once

#include <functional>

class DesktopService;
class QWidget;
namespace storage_survey {
struct snapshot;
}

void show_storage_cleanup(DesktopService &service, const storage_survey::snapshot &measurement, QWidget *parent,
                          std::function<void()> changed = {});
